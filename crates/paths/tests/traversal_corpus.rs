//! Path and archive traversal corpus for SEC-007.
//!
//! The corpus is data-driven on purpose: a new escape shape is one row, and the
//! table stays readable as evidence that the gate fails closed.

use std::fs;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicUsize, Ordering};

use okaki_paths::{check_archive_entry, ApprovedRoots, PathError, Rejection};

/// Archive member names that must never be extracted.
const REJECTED_ENTRIES: &[(&str, Rejection)] = &[
    ("", Rejection::EmptyEntry),
    ("/", Rejection::Absolute),
    ("//", Rejection::Absolute),
    ("/etc/passwd", Rejection::Absolute),
    ("\\windows\\system32\\config\\sam", Rejection::Absolute),
    ("C:evil.gguf", Rejection::Absolute),
    ("C:/models/x.gguf", Rejection::Absolute),
    ("C:\\models\\x.gguf", Rejection::Absolute),
    ("\\\\server\\share\\x.gguf", Rejection::Absolute),
    ("\\\\?\\C:\\models\\x.gguf", Rejection::DevicePath),
    ("\\\\.\\C:\\models\\x.gguf", Rejection::DevicePath),
    ("../evil.gguf", Rejection::ParentTraversal),
    ("..\\evil.gguf", Rejection::ParentTraversal),
    ("..", Rejection::ParentTraversal),
    ("..\\..\\windows\\win.ini", Rejection::ParentTraversal),
    ("models/../../evil.gguf", Rejection::ParentTraversal),
    ("models\\..\\..\\evil.gguf", Rejection::ParentTraversal),
    ("models/./x.gguf/../evil.gguf", Rejection::ParentTraversal),
    ("weights.gguf:$DATA", Rejection::AlternateDataStream),
    ("models/x.gguf:stream", Rejection::AlternateDataStream),
    (
        "models\\x.gguf::$INDEX_ALLOCATION",
        Rejection::AlternateDataStream,
    ),
];

/// Archive member names that are ordinary and must pass.
const ACCEPTED_ENTRIES: &[&str] = &[
    "x.gguf",
    "models/x.gguf",
    "models\\x.gguf",
    "Models/Llama-3-8B.Q4_K_M.gguf",
    "a/b/c/d/e.gguf",
    "./x.gguf",
    "models//x.gguf",
    "models/x.gguf/",
    "1.00/model.gguf",
];

#[test]
fn archive_corpus_rejects_escapes() {
    for (name, expected) in REJECTED_ENTRIES {
        let error = match check_archive_entry(name) {
            Ok(()) => panic!("{name:?} must be rejected"),
            Err(error) => error,
        };
        assert_eq!(
            error.rejection(),
            Some(*expected),
            "{name:?} must be rejected as {expected:?}, got {error}"
        );
        assert!(
            error.to_string().contains(name),
            "the operator message must name the rejected member, got {error}"
        );
    }
}

#[test]
fn archive_corpus_accepts_ordinary_names() {
    for name in ACCEPTED_ENTRIES {
        assert!(
            check_archive_entry(name).is_ok(),
            "{name:?} is an ordinary member name and must pass"
        );
    }
}

#[test]
fn rejected_paths_carry_the_operator_code() {
    let error = check_archive_entry("../evil.gguf").unwrap_err();
    assert_eq!(error.code().0, "OKK-SEC-0103");
}

/// A temporary directory that removes itself, so the corpus leaves nothing.
struct Sandbox {
    root: PathBuf,
}

static SEQUENCE: AtomicUsize = AtomicUsize::new(0);

impl Sandbox {
    fn new(label: &str) -> Option<Self> {
        let unique = SEQUENCE.fetch_add(1, Ordering::Relaxed);
        let root = std::env::temp_dir().join(format!("okaki-paths-{label}-{unique}"));
        let _ = fs::remove_dir_all(&root);
        fs::create_dir_all(root.join("models")).ok()?;
        fs::write(root.join("models/x.gguf"), b"gguf").ok()?;
        Some(Self { root })
    }

    /// Approved roots over the sandbox, or `None` when the host cannot support
    /// the test (a temp directory reached through a reparse point, for example).
    fn roots(&self) -> Option<ApprovedRoots> {
        match ApprovedRoots::new(&[self.root.join("models")]) {
            Ok(roots) => Some(roots),
            Err(PathError::Rejected {
                reason: Rejection::ReparsePoint,
                ..
            }) => None,
            Err(error) => panic!("the sandbox root must be acceptable, got {error}"),
        }
    }
}

impl Drop for Sandbox {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.root);
    }
}

#[test]
fn roots_fail_closed_when_none_are_configured() {
    assert_eq!(
        ApprovedRoots::new(&[]).unwrap_err(),
        PathError::NoApprovedRoots
    );
}

#[test]
fn resolve_accepts_a_path_inside_the_root() {
    let Some(sandbox) = Sandbox::new("inside") else {
        return;
    };
    let Some(roots) = sandbox.roots() else { return };
    let candidate = sandbox.root.join("models").join("x.gguf");
    let resolved = okaki_paths::resolve_within(&candidate, &roots).expect("inside the root");
    assert_eq!(resolved, fs::canonicalize(&candidate).expect("canonical"));
    assert!(roots.contains(&resolved));
}

#[test]
fn resolve_rejects_a_sibling_outside_the_root() {
    let Some(sandbox) = Sandbox::new("outside") else {
        return;
    };
    let Some(roots) = sandbox.roots() else { return };
    let candidate = sandbox.root.join("elsewhere.gguf");
    fs::write(&candidate, b"gguf").expect("write the sibling");
    let error = okaki_paths::resolve_within(&candidate, &roots).unwrap_err();
    assert_eq!(error.rejection(), Some(Rejection::OutsideApprovedRoot));
}

#[test]
fn resolve_rejects_traversal_before_it_touches_the_filesystem() {
    let Some(sandbox) = Sandbox::new("traversal") else {
        return;
    };
    let Some(roots) = sandbox.roots() else { return };
    // `..` inside an otherwise valid root: rejected on syntax, and the target
    // above the root is never opened even though it exists.
    let candidate = sandbox
        .root
        .join("models")
        .join("..")
        .join("elsewhere.gguf");
    let error = okaki_paths::resolve_within(&candidate, &roots).unwrap_err();
    assert_eq!(error.rejection(), Some(Rejection::ParentTraversal));
}

#[test]
fn resolve_rejects_device_prefixes_and_data_streams() {
    let Some(sandbox) = Sandbox::new("syntax") else {
        return;
    };
    let Some(roots) = sandbox.roots() else { return };
    let candidates = [
        (r"\\?\C:\Windows\win.ini", Rejection::DevicePath),
        (r"\\.\C:\Windows\win.ini", Rejection::DevicePath),
    ];
    for (text, expected) in candidates {
        let error = okaki_paths::resolve_within(Path::new(text), &roots).unwrap_err();
        assert_eq!(
            error.rejection(),
            Some(expected),
            "{text} must be rejected as {expected:?}"
        );
    }
    let stream = sandbox.root.join("models").join("x.gguf:$DATA");
    let error = okaki_paths::resolve_within(&stream, &roots).unwrap_err();
    assert_eq!(error.rejection(), Some(Rejection::AlternateDataStream));
}

#[test]
fn resolve_rejects_a_missing_path_rather_than_guessing() {
    let Some(sandbox) = Sandbox::new("missing") else {
        return;
    };
    let Some(roots) = sandbox.roots() else { return };
    let candidate = sandbox.root.join("models").join("absent.gguf");
    assert!(matches!(
        okaki_paths::resolve_within(&candidate, &roots),
        Err(PathError::Unresolvable { .. })
    ));
}

#[cfg(windows)]
fn create_link(target: &Path, link: &Path) -> std::io::Result<()> {
    std::os::windows::fs::symlink_dir(target, link)
}

#[cfg(not(windows))]
fn create_link(target: &Path, link: &Path) -> std::io::Result<()> {
    std::os::unix::fs::symlink(target, link)
}

#[test]
fn resolve_rejects_a_link_that_leaves_the_root() {
    let Some(sandbox) = Sandbox::new("link") else {
        return;
    };
    let Some(roots) = sandbox.roots() else { return };
    // Creating a link needs a privilege or Developer Mode on Windows; when the
    // host cannot, the corpus degrades rather than failing.
    if let Err(error) = create_link(&sandbox.root, &sandbox.root.join("models").join("escape")) {
        eprintln!("skipping the link-escape case: {error}");
        return;
    }
    let candidate = sandbox
        .root
        .join("models")
        .join("escape")
        .join("elsewhere.gguf");
    fs::write(sandbox.root.join("elsewhere.gguf"), b"gguf").expect("write the target");
    let error = okaki_paths::resolve_within(&candidate, &roots).unwrap_err();
    assert_eq!(
        error.rejection(),
        Some(Rejection::ReparsePoint),
        "a link out of the root must be named as such, got {error}"
    );
}

#[test]
fn roots_reject_a_root_that_is_itself_a_link() {
    let Some(sandbox) = Sandbox::new("linked-root") else {
        return;
    };
    let real = sandbox.root.join("real");
    fs::create_dir_all(real.join("models")).expect("create the real root");
    let link = sandbox.root.join("linked");
    if let Err(error) = create_link(&real, &link) {
        eprintln!("skipping the linked-root case: {error}");
        return;
    }
    let error = ApprovedRoots::new(&[link.join("models")]).unwrap_err();
    assert_eq!(error.rejection(), Some(Rejection::ReparsePoint));
}
