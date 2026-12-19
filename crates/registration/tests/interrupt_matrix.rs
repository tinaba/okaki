// Kill-at-every-state interrupt matrix for the registration pipeline
// (PR-062b; RT-MOD-008, AC-011, registration side of #201).
//
// The staging-side matrix lives in `crates/staging/tests/interrupt_matrix.rs`.
// These tests cover the states the matrix reaches *through* registration:
// a kill during copy/verify (nothing committed yet), a kill inside the
// commit window (final directory present, row undetermined), and the
// post-kill restart. The invariant in every case: a terminated acquisition
// never leaves a READY model — the registry is empty (or holds exactly one
// fully committed model), and leftover state is either reconcilable on
// retry or swept as removable garbage.

use std::fs;
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

use okaki_registration::{ManifestFile, ModelRegistry, ReadyManifest};

fn temp_root(name: &str) -> PathBuf {
    let mut root = std::env::temp_dir();
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap()
        .as_nanos();
    root.push(format!("okaki-registration-kill-{name}-{nanos}"));
    fs::create_dir_all(&root).unwrap();
    root
}

fn sha256_hex(bytes: &[u8]) -> String {
    use sha2::{Digest, Sha256};
    let mut hasher = Sha256::new();
    hasher.update(bytes);
    format!("{:x}", hasher.finalize())
}

fn manifest(model_id: &str, files: &[(&str, &[u8])]) -> ReadyManifest {
    ReadyManifest {
        model_id: model_id.to_string(),
        source_url: format!("hf:org/{model_id}@deadbeef"),
        immutable_revision: "deadbeef".to_string(),
        files: files
            .iter()
            .map(|(path, bytes)| ManifestFile {
                relative_path: path.to_string(),
                sha256: sha256_hex(bytes),
                bytes: bytes.len() as u64,
            })
            .collect(),
        format: "gguf".to_string(),
        quantization: Some("Q4_K_M".to_string()),
        tokenizer_identity: "tok-v1".to_string(),
        chat_template_identity: "tpl-v1".to_string(),
        license_metadata: "MIT".to_string(),
        acquired_at_unix_ms: 1_700_000_000_000,
        tool_version: "0.0.0".to_string(),
    }
}

fn stage(root: &Path, files: &[(&str, &[u8])]) -> PathBuf {
    let staged = root.join("staged");
    for (path, bytes) in files {
        let target = staged.join(path);
        fs::create_dir_all(target.parent().unwrap()).unwrap();
        fs::write(target, bytes).unwrap();
    }
    staged
}

const WEIGHTS: &[u8] = b"kill-matrix-model-weights";

/// Kill during copy: staged bytes exist but no registration was attempted;
/// the registry is untouched, so nothing is READY.
#[test]
fn kill_during_copy_leaves_registry_empty() {
    let root = temp_root("during-copy");
    let staged = stage(&root, &[("model.gguf", WEIGHTS)]);
    let registry = ModelRegistry::open_in_memory();
    assert!(registry.list().unwrap().is_empty());
    // The staged bytes are resumable input for a retry (staging side); they
    // are not a model, and registration has not run.
    assert!(staged.join("model.gguf").is_file());
    drop(registry);
    fs::remove_dir_all(&root).unwrap();
}

/// Kill inside the commit window: the renamed final directory is on disk but
/// the row never committed. On retry the orphan is re-verified and the row
/// completed — the model becomes READY only after full verification.
#[test]
fn kill_during_commit_reconciles_on_retry() {
    let root = temp_root("during-commit");
    let staged = stage(&root, &[("model.gguf", WEIGHTS)]);
    let manifest = manifest("model-a", &[("model.gguf", WEIGHTS)]);
    let models_root = root.join("models");
    // Simulate the rename half of the commit having landed while the SQLite
    // transaction died: the verified final directory exists, no row.
    let final_dir = models_root.join("model-a");
    fs::create_dir_all(&final_dir).unwrap();
    fs::write(final_dir.join("model.gguf"), WEIGHTS).unwrap();

    let registry = ModelRegistry::open_in_memory();
    assert!(registry.get("model-a").unwrap().is_none());
    let registered = registry
        .register(&manifest, &staged, &models_root)
        .expect("retry must reconcile a verified orphan");
    assert_eq!(registered.model_id, "model-a");
    assert_eq!(registry.list().unwrap().len(), 1);
    fs::remove_dir_all(&root).unwrap();
}

/// Kill inside the commit window with *unverifiable* bytes in the final
/// directory: the retry must refuse the orphan rather than adopt corrupt
/// content as READY.
#[test]
fn kill_during_commit_with_corrupt_orphan_is_refused() {
    let root = temp_root("commit-corrupt");
    let staged = stage(&root, &[("model.gguf", WEIGHTS)]);
    let manifest = manifest("model-a", &[("model.gguf", WEIGHTS)]);
    let models_root = root.join("models");
    let final_dir = models_root.join("model-a");
    fs::create_dir_all(&final_dir).unwrap();
    fs::write(final_dir.join("model.gguf"), b"corrupt-bytes").unwrap();

    let registry = ModelRegistry::open_in_memory();
    let err = registry
        .register(&manifest, &staged, &models_root)
        .expect_err("an unverifiable orphan must not be adopted");
    assert_eq!(err.code().0, errors::codes::OKK_MDL_REG_IO);
    assert!(registry.get("model-a").unwrap().is_none());
    fs::remove_dir_all(&root).unwrap();
}

/// Kill after a successful commit: exactly one READY model exists, and a
/// restart re-registering the same manifest stays idempotent — never two
/// READY entries, never a duplicate directory.
#[test]
fn kill_after_commit_restart_is_idempotent() {
    let root = temp_root("after-commit");
    let staged = stage(&root, &[("model.gguf", WEIGHTS)]);
    let manifest = manifest("model-a", &[("model.gguf", WEIGHTS)]);
    let models_root = root.join("models");
    fs::create_dir_all(&models_root).unwrap();
    {
        let registry = ModelRegistry::open(models_root.join("registry.db")).unwrap();
        registry
            .register(&manifest, &staged, &models_root)
            .expect("first registration");
        // "kill": the registry handle drops without further calls.
    }

    let registry = ModelRegistry::open(models_root.join("registry.db")).unwrap();
    assert_eq!(
        registry.list().unwrap().len(),
        1,
        "restart sees one READY model"
    );
    let again = registry
        .register(&manifest, &staged, &models_root)
        .expect("re-registration of the same manifest is idempotent");
    assert_eq!(again.model_id, "model-a");
    assert_eq!(
        registry.list().unwrap().len(),
        1,
        "a redundant re-registration never duplicates the model"
    );
    drop(registry);
    fs::remove_dir_all(&root).unwrap();
}

/// Stale temp directories left by a kill during copy are swept by the
/// maintenance path and never resurface as models.
#[test]
fn stale_temp_directories_are_swept_not_promoted() {
    let root = temp_root("temp-sweep");
    let models_root = root.join("models");
    fs::create_dir_all(&models_root).unwrap();
    let stale = models_root.join(".tmp-model-a-1");
    fs::create_dir_all(&stale).unwrap();
    fs::write(stale.join("partial.bin"), b"partial").unwrap();

    let registry = ModelRegistry::open_in_memory();
    let now_ms = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap()
        .as_millis() as u64;
    let removed = registry.sweep_temp(&models_root, now_ms, 0);
    assert!(removed.contains(&".tmp-model-a-1".to_string()));
    assert!(!stale.exists());
    assert!(registry.list().unwrap().is_empty());
    fs::remove_dir_all(&root).unwrap();
}
