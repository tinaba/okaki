//! `source_ref` grammar and the immutable revision-resolution contract
//! (design §5.4, PR-057; RT-MOD-001).
//!
//! A model source reference has exactly three forms:
//!
//! - `hf:<repo>@<revision>` — a Hugging Face repository at a revision.
//!   `@revision` is mandatory; a branch or tag is mutable, so acquisition
//!   must pin it to an immutable commit SHA before any byte is downloaded.
//! - `url:<https-url>#<sha256>` — an HTTPS download pinned by content
//!   digest. The fragment is the SHA-256 in 64 lower-case hex digits.
//! - `local:<path>` — a file already on disk. Imports skip the download but
//!   run the same verification/registration path; canonicalisation inside the
//!   approved roots is the ingest path's job (okaki-paths, SEC-007) and is
//!   deliberately not decided here.
//!
//! This crate owns the grammar gate only: parsing, validation, the
//! Display/parse round trip, and the [`pin_to_immutable`] contract that turns
//! a mutable `hf` revision into a commit SHA through an injectable
//! [`HfRevisionResolver`]. The concrete Hugging Face API resolver lands with
//! the acquisition PRs that own the HTTP client and credential intake
//! (PR-058/059/061), so acquisition has one grammar to call from day one.
//! Rejections surface as `OKK-MDL-SRCREF-INVALID` /
//! `OKK-MDL-REVISION-UNRESOLVED` (schema/errors.yaml).

use std::fmt;

use okaki_errors::{codes, ErrorCode};

/// A parsed, validated model source reference (design §5.4).
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub enum SourceRef {
    /// `hf:<repo>@<revision>` — repo is an `owner/name` id; revision is a
    /// branch, tag, or commit SHA.
    Hf { repo: String, revision: String },
    /// `url:<https-url>#<sha256>` — content-pinned HTTPS download.
    Url { url: String, sha256: String },
    /// `local:<path>` — file on disk; verified through the normal path.
    Local { path: String },
}

/// Why a `source_ref` was rejected. Every variant maps to the same stable
/// code; the variant itself is for logs, tests, and the rejection corpus.
#[derive(Clone, Debug, PartialEq, Eq, thiserror::Error)]
pub enum SourceRefError {
    /// The string does not start with `hf:`, `url:`, or `local:`.
    #[error("unknown scheme in '{input}': expected `hf:`, `url:`, or `local:`")]
    UnknownScheme { input: String },
    /// The `hf:` body is not `<repo>@<revision>` with a non-empty,
    /// grammar-valid repo and revision (RT-MOD-001 makes the revision
    /// mandatory).
    #[error("invalid `hf:` reference '{input}': {reason}")]
    InvalidHf { input: String, reason: String },
    /// The `url:` body is not `https://<host>...#<sha256>` with a canonical
    /// 64-hex-digit fragment.
    #[error("invalid `url:` reference '{input}': {reason}")]
    InvalidUrl { input: String, reason: String },
    /// The `local:` body is empty.
    #[error("invalid `local:` reference '{input}': {reason}")]
    InvalidLocal { input: String, reason: String },
}

impl SourceRefError {
    /// The stable registry code every rejection surfaces as.
    pub fn code(&self) -> ErrorCode {
        ErrorCode(codes::OKK_MDL_SRCREF_INVALID)
    }
}

/// Parses and validates a `source_ref` string. Display round-trips:
/// `SourceRef::parse(&r)?.to_string() == r` for every accepted `r`.
impl SourceRef {
    pub fn parse(input: &str) -> Result<Self, SourceRefError> {
        let reject_hf = |reason: String| SourceRefError::InvalidHf {
            input: input.to_string(),
            reason,
        };
        let reject_url = |reason: String| SourceRefError::InvalidUrl {
            input: input.to_string(),
            reason,
        };
        let reject_local = |reason: String| SourceRefError::InvalidLocal {
            input: input.to_string(),
            reason,
        };

        if let Some(body) = input.strip_prefix("hf:") {
            let (repo, revision) = body.split_once('@').ok_or_else(|| {
                reject_hf("missing `@<revision>`: the revision is mandatory (RT-MOD-001)".into())
            })?;
            if !valid_hf_repo(repo) {
                return Err(reject_hf(format!(
                    "`{repo}` is not an `owner/name` id of [A-Za-z0-9._-] segments"
                )));
            }
            if revision.is_empty() || contains_forbidden(&['@', '#'], revision) {
                return Err(reject_hf(
                    "revision must be non-empty and free of `@` and `#`".into(),
                ));
            }
            if revision
                .chars()
                .any(|c| c.is_whitespace() || c.is_control())
            {
                return Err(reject_hf("revision must not contain whitespace".into()));
            }
            Ok(Self::Hf {
                repo: repo.to_string(),
                revision: revision.to_string(),
            })
        } else if let Some(body) = input.strip_prefix("url:") {
            if !body.starts_with("https://") {
                return Err(reject_url("scheme must be exactly `https://`".into()));
            }
            let (url, fragment) = body.split_once('#').ok_or_else(|| {
                reject_url("missing `#<sha256>` fragment: a url reference is content-pinned".into())
            })?;
            if fragment.contains('#') {
                return Err(reject_url("exactly one `#` fragment is allowed".into()));
            }
            if !is_canonical_sha256_hex(fragment) {
                return Err(reject_url(
                    "fragment must be a SHA-256 in 64 lower-case hex digits".into(),
                ));
            }
            let after_scheme = &url["https://".len()..];
            let hostport = after_scheme.split(['/', '?']).next().unwrap_or("");
            if hostport.is_empty()
                || !hostport
                    .chars()
                    .all(|c| !c.is_whitespace() && !c.is_control())
            {
                return Err(reject_url("a non-empty host is required".into()));
            }
            if hostport.starts_with('[') {
                // Bracketed IPv6 literal: `[<address>]` with an optional
                // numeric port after the closing bracket (RFC 3986 §3.2.2).
                // The colons inside the brackets belong to the address, so
                // the DNS host/port split below must not apply to them.
                if !is_ipv6_authority(hostport) {
                    return Err(reject_url(
                        "a bracketed host must be an IPv6 literal in `[...]` with an optional numeric port"
                            .into(),
                    ));
                }
            } else {
                // Split off an optional port: it must be present and fully
                // numeric, so `https://:443/…` or `https://host:abc/…` are
                // rejected instead of being treated as valid hosts.
                let host = match hostport.split_once(':') {
                    Some((h, port)) => {
                        if port.is_empty() || !port.chars().all(|c| c.is_ascii_digit()) {
                            return Err(reject_url("the port must be numeric".into()));
                        }
                        h
                    }
                    None => hostport,
                };
                if host.is_empty()
                    || !host
                        .chars()
                        .all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '.')
                {
                    return Err(reject_url(
                        "the host must be a non-empty DNS name (letters, digits, `-`, `.`)".into(),
                    ));
                }
            }
            if url.chars().any(|c| c.is_whitespace() || c.is_control()) {
                return Err(reject_url("url must not contain whitespace".into()));
            }
            Ok(Self::Url {
                url: url.to_string(),
                sha256: fragment.to_string(),
            })
        } else if let Some(body) = input.strip_prefix("local:") {
            if body.is_empty() {
                return Err(reject_local("path must be non-empty".into()));
            }
            if body.contains('\0') {
                return Err(reject_local("path must not contain NUL".into()));
            }
            // Root containment and canonicalisation are decided by the
            // ingest path through okaki-paths (SEC-007), not here.
            Ok(Self::Local {
                path: body.to_string(),
            })
        } else {
            Err(SourceRefError::UnknownScheme {
                input: input.to_string(),
            })
        }
    }

    /// Whether an `hf` revision is already an immutable commit SHA
    /// (40- or 64-digit lower-case hex) and therefore needs no resolution.
    pub fn revision_is_immutable(&self) -> bool {
        match self {
            Self::Hf { revision, .. } => is_commit_sha(revision),
            // A url reference is pinned by content digest, and a local file
            // is pinned by the VERIFY step's digest; neither resolves a
            // mutable name.
            Self::Url { .. } | Self::Local { .. } => true,
        }
    }
}

impl fmt::Display for SourceRef {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Hf { repo, revision } => write!(f, "hf:{repo}@{revision}"),
            Self::Url { url, sha256 } => write!(f, "url:{url}#{sha256}"),
            Self::Local { path } => write!(f, "local:{path}"),
        }
    }
}

/// Resolves a mutable Hugging Face revision (branch or tag) to the immutable
/// commit SHA it currently names (RT-MOD-001).
///
/// The concrete Hugging Face API implementation lands with the acquisition
/// PRs that own the HTTP client and credential intake; tests and the offline
/// path inject their own. Implementations are synchronous by contract; an
/// async caller wraps them at its boundary so the grammar crate keeps no
/// runtime dependency.
pub trait HfRevisionResolver {
    /// Resolves `revision` in `repo` to a full commit SHA.
    fn resolve_revision(&self, repo: &str, revision: &str) -> Result<String, RevisionError>;
}

/// Why a revision could not be pinned. Surfaces to the operator as
/// `OKK-MDL-REVISION-UNRESOLVED`; the variant is for logs and audit.
#[derive(Clone, Debug, PartialEq, Eq, thiserror::Error)]
pub enum RevisionError {
    /// The revision does not exist, or the repository is gated and the
    /// caller has no acceptable credential.
    #[error("revision '{revision}' of '{repo}' could not be resolved")]
    Unresolvable { repo: String, revision: String },
    /// The resolver answered, but not with a full commit SHA — a resolver
    /// defect, treated as fail-closed as an unresolvable revision.
    #[error("resolver returned a non-SHA pin for '{repo}@{revision}': `{response}`")]
    MalformedResponse {
        repo: String,
        revision: String,
        response: String,
    },
}

impl RevisionError {
    /// The stable registry code every resolution failure surfaces as.
    pub fn code(&self) -> ErrorCode {
        ErrorCode(codes::OKK_MDL_REVISION_UNRESOLVED)
    }
}

/// A source reference whose model identity cannot change under it: an `hf`
/// reference pinned to a commit SHA, a content-pinned url, or a local path
/// that VERIFY digests.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum PinnedSourceRef {
    Hf { repo: String, commit_sha: String },
    Url { url: String, sha256: String },
    Local { path: String },
}

/// Pins a parsed reference to an immutable identity before any download
/// begins (RT-MOD-001). Mutable `hf` revisions go through `resolver`; the
/// result is validated as a full commit SHA so a faulty resolver fails
/// closed instead of smuggling a mutable name into the pinned form.
pub fn pin_to_immutable<R: HfRevisionResolver + ?Sized>(
    reference: &SourceRef,
    resolver: &R,
) -> Result<PinnedSourceRef, PinError> {
    match reference {
        SourceRef::Hf { repo, revision } => {
            let commit_sha = if is_commit_sha(revision) {
                revision.clone()
            } else {
                resolver
                    .resolve_revision(repo, revision)
                    .map_err(|e| PinError {
                        source: e,
                        repo: repo.clone(),
                        revision: revision.clone(),
                    })?
            };
            if !is_commit_sha(&commit_sha) {
                return Err(PinError {
                    source: RevisionError::MalformedResponse {
                        repo: repo.clone(),
                        revision: revision.clone(),
                        response: commit_sha,
                    },
                    repo: repo.clone(),
                    revision: revision.clone(),
                });
            }
            Ok(PinnedSourceRef::Hf {
                repo: repo.clone(),
                commit_sha,
            })
        }
        SourceRef::Url { url, sha256 } => Ok(PinnedSourceRef::Url {
            url: url.clone(),
            sha256: sha256.clone(),
        }),
        SourceRef::Local { path } => Ok(PinnedSourceRef::Local { path: path.clone() }),
    }
}

/// Pinning failed; carries the resolver error next to the identity that
/// failed to pin, for the audit log.
#[derive(Clone, Debug, thiserror::Error)]
#[error("could not pin '{repo}@{revision}': {source}")]
pub struct PinError {
    pub source: RevisionError,
    pub repo: String,
    pub revision: String,
}

/// Hugging Face repository ids are always `owner/name`: exactly two
/// non-empty segments of `[A-Za-z0-9._-]`.
fn valid_hf_repo(repo: &str) -> bool {
    let mut segments = repo.split('/');
    let Some(first) = segments.next() else {
        return false;
    };
    let Some(second) = segments.next() else {
        return false;
    };
    segments.next().is_none()
        && !first.is_empty()
        && !second.is_empty()
        && [first, second].into_iter().all(|s| {
            s.chars()
                .all(|c| c.is_ascii_alphanumeric() || "-_.".contains(c))
        })
}

fn is_commit_sha(value: &str) -> bool {
    (value.len() == 40 || value.len() == 64)
        && value
            .chars()
            .all(|c| c.is_ascii_hexdigit() && !c.is_ascii_uppercase())
}

fn is_canonical_sha256_hex(value: &str) -> bool {
    value.len() == 64
        && value
            .chars()
            .all(|c| c.is_ascii_digit() || ('a'..='f').contains(&c))
}

/// Returns true when `hostport` is a bracketed IPv6 authority:
/// `[<address>]` with an optional numeric port after the closing bracket
/// (RFC 3986 §3.2.2). Anything else — unbalanced brackets, zone indexes,
/// non-numeric ports, trailing characters — is rejected.
fn is_ipv6_authority(hostport: &str) -> bool {
    let Some(rest) = hostport.strip_prefix('[') else {
        return false;
    };
    let Some((addr, tail)) = rest.split_once(']') else {
        return false;
    };
    if !valid_ipv6_address(addr) {
        return false;
    }
    // Only an optional `:<port>` may follow the closing bracket.
    match tail.strip_prefix(':') {
        None => tail.is_empty(),
        Some(port) => !port.is_empty() && port.chars().all(|c| c.is_ascii_digit()),
    }
}

/// Validates the IPv6 address text inside URL brackets (brackets excluded).
///
/// Structural grammar check (not a full resolver): 16-bit groups of 1–4 hex
/// digits separated by single colons, at most one `::` compression covering
/// one or more groups, and an optional dotted-quad IPv4 tail in the final
/// position. Without compression there must be exactly eight groups (the
/// dotted-quad tail counts as two); with `::` at most seven.
fn valid_ipv6_address(addr: &str) -> bool {
    if addr.is_empty() {
        return false;
    }
    let (left, right) = match addr.split_once("::") {
        Some((l, r)) => (Some(l), Some(r)),
        None => (Some(addr), None),
    };
    if right.is_some_and(|r| r.contains("::")) {
        return false;
    }
    // A dotted-quad tail may only sit in the final position of the address,
    // so it is allowed on the right side (or the only side).
    let left_ok = left.is_none_or(|l| valid_ipv6_side(l, right.is_none()));
    let right_ok = right.is_none_or(|r| valid_ipv6_side(r, true));
    if !left_ok || !right_ok {
        return false;
    }
    let total = ipv6_group_count(left.unwrap_or("")) + ipv6_group_count(right.unwrap_or(""));
    match right {
        None => total == 8,
        Some(_) => total <= 7,
    }
}

/// Validates one `::`-delimited side of an IPv6 literal: colon-separated
/// groups of 1–4 hex digits, with a dotted-quad tail allowed only when
/// `allow_dotted_last` and only in final position.
fn valid_ipv6_side(side: &str, allow_dotted_last: bool) -> bool {
    if side.is_empty() {
        return true;
    }
    let parts: Vec<&str> = side.split(':').collect();
    parts.iter().enumerate().all(|(i, group)| {
        if allow_dotted_last && i + 1 == parts.len() && group.contains('.') {
            is_dotted_quad(group)
        } else {
            !group.is_empty() && group.len() <= 4 && group.chars().all(|c| c.is_ascii_hexdigit())
        }
    })
}

/// Counts the 16-bit groups on one `::`-delimited side; a dotted-quad tail
/// counts as two groups.
fn ipv6_group_count(side: &str) -> usize {
    if side.is_empty() {
        return 0;
    }
    let last = side.rsplit(':').next().unwrap_or("");
    side.split(':').count() + usize::from(last.contains('.'))
}

/// Validates a dotted-quad IPv4 tail: exactly four decimal octets in 0..=255.
fn is_dotted_quad(s: &str) -> bool {
    let mut octets = s.split('.');
    (0..4).all(|_| match octets.next() {
        Some(part) => {
            !part.is_empty()
                && part.len() <= 3
                && part.chars().all(|c| c.is_ascii_digit())
                && part.parse::<u8>().is_ok()
        }
        None => false,
    }) && octets.next().is_none()
}

fn contains_forbidden(chars: &[char], value: &str) -> bool {
    value.chars().any(|c| chars.contains(&c))
}
