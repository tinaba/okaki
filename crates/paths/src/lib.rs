//! Path security for model and staging roots (SEC-007, design §9).
//!
//! Model paths are untrusted input: a `local:<path>` source reference, a
//! staging directory, or an archive member name can all try to name a file
//! outside the roots the operator approved. This crate is the only place that
//! decides, and it fails closed. A candidate is rejected on its syntax before
//! the filesystem is touched, and only a path that canonicalises inside an
//! approved root is ever handed back.
//!
//! Two entry points cover the two shapes of input:
//!
//! - [`resolve_within`] canonicalises a real path and proves root containment.
//! - [`check_archive_entry`] validates an archive member name before anything
//!   is written to disk.
//!
//! Control-plane wiring (configuration of the roots, and the registration path
//! that calls this crate) belongs to model acquisition; the primitive lands
//! first so the ingest path has one gate to call.

use std::fs;
use std::path::{Component, Path, PathBuf};

use okaki_errors::{codes, ErrorCode};

/// Why a candidate was rejected.
///
/// Every variant surfaces to the operator as the same code; the variant itself
/// is for logs, tests, and the traversal corpus, not part of the API contract.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, thiserror::Error)]
pub enum Rejection {
    /// A `..` component that would walk above the approved root.
    #[error("parent traversal (`..`)")]
    ParentTraversal,
    /// A drive or leading separator where a member name is required.
    #[error("absolute path where a member name is required")]
    Absolute,
    /// A `\\?\` extended-length or `\\.\` device prefix.
    #[error("device or extended-length prefix")]
    DevicePath,
    /// An NTFS alternate data stream (`weights.gguf:$DATA`).
    #[error("alternate data stream")]
    AlternateDataStream,
    /// The canonical path is outside every approved root.
    #[error("outside every approved root")]
    OutsideApprovedRoot,
    /// The path, or an ancestor of it, is a symbolic link or junction.
    #[error("symbolic link or junction in the path")]
    ReparsePoint,
    /// An archive member name with nothing in it.
    #[error("empty member name")]
    EmptyEntry,
}

/// A path that could not be approved, and why.
#[derive(Clone, Debug, PartialEq, Eq, thiserror::Error)]
pub enum PathError {
    /// Rejected on syntax, or proven to sit outside the approved roots.
    #[error("rejected '{path}': {reason}")]
    Rejected { path: String, reason: Rejection },
    /// The path names something that cannot be canonicalised.
    #[error("cannot resolve '{path}': {reason}")]
    Unresolvable { path: String, reason: String },
    /// The path could not be inspected for reparse points.
    #[error("cannot inspect '{path}': {reason}")]
    Unreadable { path: String, reason: String },
    /// The deployment approved no roots, so no path can be inside one.
    #[error("no approved root is configured for model and staging paths")]
    NoApprovedRoots,
}

impl PathError {
    /// The operator-visible code every path decision surfaces as (design §5.1).
    pub fn code(&self) -> ErrorCode {
        ErrorCode(codes::OKK_SEC_0103)
    }

    /// The syntax or containment reason, when there is one.
    pub fn rejection(&self) -> Option<Rejection> {
        match self {
            Self::Rejected { reason, .. } => Some(*reason),
            Self::Unresolvable { .. } | Self::Unreadable { .. } | Self::NoApprovedRoots => None,
        }
    }
}

/// The roots a model or staging path is allowed to resolve inside.
///
/// Roots are canonicalised once at construction and must not themselves be
/// symbolic links or junctions, so containment is not re-argued per call.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ApprovedRoots {
    roots: Vec<PathBuf>,
}

impl ApprovedRoots {
    /// Canonicalise and validate the configured roots.
    ///
    /// Fails closed on an empty list, on a root that does not exist, and on a
    /// root reached through a symbolic link or junction.
    pub fn new(configured: &[PathBuf]) -> Result<Self, PathError> {
        if configured.is_empty() {
            return Err(PathError::NoApprovedRoots);
        }
        let mut roots: Vec<PathBuf> = Vec::with_capacity(configured.len());
        for raw in configured {
            let text = raw.to_string_lossy().into_owned();
            reject_path_syntax(raw).map_err(|reason| PathError::Rejected { path: text, reason })?;
            if let Some(link) = scan_links(raw)? {
                return Err(PathError::Rejected {
                    path: link.to_string_lossy().into_owned(),
                    reason: Rejection::ReparsePoint,
                });
            }
            let canonical = canonicalise(raw)?;
            if !roots.contains(&canonical) {
                roots.push(canonical);
            }
        }
        Ok(Self { roots })
    }

    /// The canonical roots, in configured order.
    pub fn as_slice(&self) -> &[PathBuf] {
        &self.roots
    }

    /// True when an already-canonical path sits inside one of the roots.
    pub fn contains(&self, canonical: &Path) -> bool {
        self.roots.iter().any(|root| canonical.starts_with(root))
    }
}

/// Canonicalise `candidate` and prove it resolves inside `roots`.
///
/// The candidate must exist: `local:<path>` references and staging directories
/// are validated at the point where okaki is about to read them, and a path
/// that cannot be canonicalised cannot be proven safe either.
pub fn resolve_within(candidate: &Path, roots: &ApprovedRoots) -> Result<PathBuf, PathError> {
    let text = candidate.to_string_lossy().into_owned();
    reject_path_syntax(candidate).map_err(|reason| PathError::Rejected {
        path: text.clone(),
        reason,
    })?;
    if let Some(link) = scan_links(candidate)? {
        return Err(PathError::Rejected {
            path: link.to_string_lossy().into_owned(),
            reason: Rejection::ReparsePoint,
        });
    }
    let canonical = canonicalise(candidate)?;
    if roots.contains(&canonical) {
        return Ok(canonical);
    }
    Err(PathError::Rejected {
        path: text,
        reason: Rejection::OutsideApprovedRoot,
    })
}

/// Validate an archive member name before any of it is written to disk.
///
/// Member names are specified with forward slashes but are extracted on
/// Windows, where a backslash is an equally valid separator. Splitting on both
/// is what keeps `..\evil` unreachable even on a non-Windows control plane.
pub fn check_archive_entry(name: &str) -> Result<(), PathError> {
    let reject = |reason: Rejection| PathError::Rejected {
        path: name.to_owned(),
        reason,
    };
    if name.is_empty() {
        return Err(reject(Rejection::EmptyEntry));
    }
    if has_device_prefix(name) {
        return Err(reject(Rejection::DevicePath));
    }
    let parts: Vec<&str> = name
        .split(['/', '\\'])
        .filter(|part| !part.is_empty())
        .collect();
    if name.starts_with(['/', '\\']) || is_drive_component(parts.first().copied().unwrap_or("")) {
        return Err(reject(Rejection::Absolute));
    }
    if parts.contains(&"..") {
        return Err(reject(Rejection::ParentTraversal));
    }
    if parts
        .iter()
        .any(|part| !is_drive_component(part) && part.contains(':'))
    {
        return Err(reject(Rejection::AlternateDataStream));
    }
    Ok(())
}

/// Reject the shapes that must never reach the filesystem.
fn reject_path_syntax(path: &Path) -> Result<(), Rejection> {
    let text = path.to_string_lossy();
    if has_device_prefix(&text) {
        return Err(Rejection::DevicePath);
    }
    if path
        .components()
        .any(|component| component == Component::ParentDir)
    {
        return Err(Rejection::ParentTraversal);
    }
    if has_alternate_data_stream(&text) {
        return Err(Rejection::AlternateDataStream);
    }
    Ok(())
}

fn canonicalise(path: &Path) -> Result<PathBuf, PathError> {
    fs::canonicalize(path).map_err(|error| PathError::Unresolvable {
        path: path.to_string_lossy().into_owned(),
        reason: error.to_string(),
    })
}

/// `\\?\` (extended length, verbatim) and `\\.\` (device) prefixes.
fn has_device_prefix(text: &str) -> bool {
    text.starts_with(r"\\?\") || text.starts_with(r"\\.\")
}

/// A colon is a drive only as `X:` followed by a separator or the end of text.
fn is_drive_colon(text: &str, at: usize) -> bool {
    at == 1 && matches!(text[at + 1..].chars().next(), None | Some('\\') | Some('/'))
}

/// True when the text carries a colon that is not a drive letter.
fn has_alternate_data_stream(text: &str) -> bool {
    let mut start = 0;
    while let Some(offset) = text[start..].find(':') {
        let at = start + offset;
        if !is_drive_colon(text, at) {
            return true;
        }
        start = at + 1;
    }
    false
}

/// A leading `C:` drive reference, whether bare (`C:`) or drive-relative
/// (`C:evil.gguf`).
fn is_drive_component(part: &str) -> bool {
    let mut chars = part.chars();
    matches!(
        (chars.next(), chars.next()),
        (Some(head), Some(':')) if head.is_ascii_alphabetic()
    )
}

/// The first symbolic link, junction, or reparse point on or above `path`.
///
/// Ancestors that do not exist yet are skipped: the candidate may name a file
/// that has not been written, and a missing tail cannot be a reparse point.
fn scan_links(path: &Path) -> Result<Option<PathBuf>, PathError> {
    first_link(path).map_err(|error| PathError::Unreadable {
        path: path.to_string_lossy().into_owned(),
        reason: error.to_string(),
    })
}

fn first_link(path: &Path) -> std::io::Result<Option<PathBuf>> {
    for ancestor in path.ancestors() {
        let meta = match fs::symlink_metadata(ancestor) {
            Ok(meta) => meta,
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => continue,
            Err(error) => return Err(error),
        };
        #[cfg(windows)]
        {
            use std::os::windows::fs::MetadataExt;
            // FILE_ATTRIBUTE_REPARSE_POINT.
            if meta.file_attributes() & 0x0400 != 0 {
                return Ok(Some(ancestor.to_path_buf()));
            }
        }
        #[cfg(not(windows))]
        {
            if meta.file_type().is_symlink() {
                return Ok(Some(ancestor.to_path_buf()));
            }
        }
    }
    Ok(None)
}
