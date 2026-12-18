//! Observable-behavior tests for VERIFY + REGISTER (PR-060; RT-MOD-005/006/011, AC-011).

use std::fs;
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};

use okaki_registration::{
    manifest_digest, validate_manifest, ManifestFile, ModelRegistry, ReadyManifest,
    RegistrationError,
};

fn temp_root(name: &str) -> PathBuf {
    let mut root = std::env::temp_dir();
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap()
        .as_nanos();
    root.push(format!("okaki-registration-{name}-{nanos}"));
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

/// Stages `files` under `root/staged` and returns the staged dir.
fn stage(root: &Path, files: &[(&str, &[u8])]) -> PathBuf {
    let staged = root.join("staged");
    for (path, bytes) in files {
        let target = staged.join(path);
        fs::create_dir_all(target.parent().unwrap()).unwrap();
        fs::write(target, bytes).unwrap();
    }
    staged
}

const MODEL_A: &[u8] = b"tensor-bytes-A";
const MODEL_B: &[u8] = b"tensor-bytes-B-longer";
const TOKENIZER: &[u8] = b"tokenizer.json";

#[test]
fn register_verifies_every_file_and_commits_ready() {
    let root = temp_root("register-ok");
    let staged = stage(
        &root,
        &[("model.gguf", MODEL_A), ("nested/tok.json", TOKENIZER)],
    );
    let manifest = manifest(
        "model-a",
        &[("model.gguf", MODEL_A), ("nested/tok.json", TOKENIZER)],
    );
    let registry = ModelRegistry::open_in_memory();
    let models_root = root.join("models");

    let registered = registry
        .register(&manifest, &staged, &models_root)
        .expect("registration must succeed");
    assert_eq!(registered.model_id, "model-a");
    assert_eq!(
        registered.manifest_digest,
        manifest_digest(&manifest).unwrap()
    );

    // The files are committed under the model ID directory, not the temp dir.
    assert!(models_root.join("model-a/model.gguf").is_file());
    assert!(models_root.join("model-a/nested/tok.json").is_file());
    assert!(!models_root.join("model-a").join(".tmp-model-a-0").exists());

    // The registry now serves exactly the committed manifest.
    let stored = registry
        .get("model-a")
        .unwrap()
        .expect("model must be READY");
    assert_eq!(stored.manifest, manifest);
    assert_eq!(registry.list().unwrap().len(), 1);

    fs::remove_dir_all(&root).unwrap();
}

#[test]
fn digest_mismatch_never_registers_and_leaves_no_directory() {
    let root = temp_root("digest-mismatch");
    let staged = stage(&root, &[("model.gguf", MODEL_A)]);
    // The manifest expects different content than what was staged.
    let manifest = manifest("model-a", &[("model.gguf", MODEL_B)]);
    let registry = ModelRegistry::open_in_memory();
    let models_root = root.join("models");

    let err = registry
        .register(&manifest, &staged, &models_root)
        .expect_err("corrupt staged content must be refused");
    assert_eq!(err.code().0, errors::codes::OKK_MDL_REG_DIGEST_MISMATCH);
    assert!(registry.get("model-a").unwrap().is_none());
    assert!(!models_root.join("model-a").exists());
    // The temp dir was cleaned up, so no invisible partial state remains.
    assert!(!models_root.join("models").exists());
    fs::remove_dir_all(&root).unwrap();
}

#[test]
fn absent_file_never_registers() {
    let root = temp_root("file-absent");
    let staged = stage(&root, &[("model.gguf", MODEL_A)]);
    let manifest = manifest(
        "model-a",
        &[("model.gguf", MODEL_A), ("missing.gguf", b"nope")],
    );
    let registry = ModelRegistry::open_in_memory();
    let models_root = root.join("models");

    let err = registry
        .register(&manifest, &staged, &models_root)
        .expect_err("a missing manifest file must be refused");
    assert_eq!(err.code().0, errors::codes::OKK_MDL_REG_FILE_ABSENT);
    assert!(registry.list().unwrap().is_empty());
    fs::remove_dir_all(&root).unwrap();
}

#[test]
fn invalid_manifest_is_refused_before_touching_storage() {
    let root = temp_root("invalid-manifest");
    let staged = stage(&root, &[("model.gguf", MODEL_A)]);
    let mut manifest = manifest("model-a", &[("model.gguf", MODEL_A)]);
    manifest.files[0].relative_path = "../escape.gguf".to_string();
    let registry = ModelRegistry::open_in_memory();
    let models_root = root.join("models");

    let err = registry
        .register(&manifest, &staged, &models_root)
        .expect_err("path-escaping manifest must be refused");
    assert_eq!(err.code().0, errors::codes::OKK_MDL_REG_MANIFEST_INVALID);
    assert!(!models_root.exists());
    assert!(validate_manifest(&manifest).is_err());
    fs::remove_dir_all(&root).unwrap();
}

#[test]
fn reregistration_is_idempotent_for_identical_manifest() {
    let root = temp_root("idempotent");
    let staged = stage(&root, &[("model.gguf", MODEL_A)]);
    let manifest = manifest("model-a", &[("model.gguf", MODEL_A)]);
    let registry = ModelRegistry::open_in_memory();
    let models_root = root.join("models");

    let first = registry.register(&manifest, &staged, &models_root).unwrap();
    let second = registry
        .register(&manifest, &staged, &models_root)
        .expect("identical re-registration must be idempotent");
    assert_eq!(first.manifest_digest, second.manifest_digest);
    assert_eq!(registry.list().unwrap().len(), 1);
    fs::remove_dir_all(&root).unwrap();
}

#[test]
fn reregistration_with_different_content_conflicts() {
    let root = temp_root("conflict");
    let staged_a = stage(&root.join("a"), &[("model.gguf", MODEL_A)]);
    let staged_b = stage(&root.join("b"), &[("model.gguf", MODEL_B)]);
    let registry = ModelRegistry::open_in_memory();
    let models_root = root.join("models");

    registry
        .register(
            &manifest("model-a", &[("model.gguf", MODEL_A)]),
            &staged_a,
            &models_root,
        )
        .unwrap();
    let err = registry
        .register(
            &manifest("model-a", &[("model.gguf", MODEL_B)]),
            &staged_b,
            &models_root,
        )
        .expect_err("a different manifest for a READY id must conflict");
    assert_eq!(err.code().0, errors::codes::OKK_MDL_REG_CONFLICT);
    // The original registration is untouched.
    assert_eq!(
        registry.list().unwrap()[0].manifest.files[0].sha256,
        sha256_hex(MODEL_A)
    );
    fs::remove_dir_all(&root).unwrap();
}

#[test]
fn occupied_target_directory_rolls_back_the_transaction() {
    let root = temp_root("occupied");
    let staged = stage(&root, &[("model.gguf", MODEL_A)]);
    let manifest = manifest("model-a", &[("model.gguf", MODEL_A)]);
    let registry = ModelRegistry::open_in_memory();
    let models_root = root.join("models");
    // An unregistered directory squatting on the target: registration must
    // refuse before copying anything, leaving the registry empty (AC-011).
    fs::create_dir_all(models_root.join("model-a")).unwrap();

    let err = registry
        .register(&manifest, &staged, &models_root)
        .expect_err("an occupied target must abort registration");
    assert!(matches!(err, RegistrationError::Io { .. }));
    assert!(registry.get("model-a").unwrap().is_none());
    fs::remove_dir_all(&root).unwrap();
}

#[test]
fn persistence_survives_reopen_and_lists_ready_models() {
    let root = temp_root("reopen");
    let db_path = root.join("registry.sqlite");
    let staged = stage(&root, &[("model.gguf", MODEL_A)]);
    let manifest = manifest("model-a", &[("model.gguf", MODEL_A)]);
    let models_root = root.join("models");

    {
        let registry = ModelRegistry::open(&db_path).unwrap();
        registry.register(&manifest, &staged, &models_root).unwrap();
    }
    let registry = ModelRegistry::open(&db_path).unwrap();
    let listed = registry.list().unwrap();
    assert_eq!(listed.len(), 1);
    assert_eq!(listed[0].manifest, manifest);
    // The database handle must be closed before the tree is removable.
    drop(registry);
    fs::remove_dir_all(&root).unwrap();
}

#[test]
fn interrupted_commit_orphan_directory_is_reconciled_on_retry() {
    let root = temp_root("orphan-reconcile");
    let staged = stage(&root, &[("model.gguf", MODEL_A)]);
    let manifest = manifest("model-a", &[("model.gguf", MODEL_A)]);
    let db_path = root.join("registry.sqlite");
    let models_root = root.join("models");
    // Simulate a crash between the directory rename and the COMMIT: the
    // final directory exists with exactly the verified bytes, but no row.
    fs::create_dir_all(models_root.join("model-a")).unwrap();
    fs::copy(
        staged.join("model.gguf"),
        models_root.join("model-a/model.gguf"),
    )
    .unwrap();

    // The retry reconciles: re-verify the bytes, then record the row.
    let registry = ModelRegistry::open(&db_path).unwrap();
    let registered = registry
        .register(&manifest, &staged, &models_root)
        .expect("orphan with verified bytes must reconcile");
    assert_eq!(registered.model_id, "model-a");
    assert!(registry.get("model-a").unwrap().is_some());

    // The reconciled row is durable and survives a reopen.
    drop(registry);
    let registry = ModelRegistry::open(&db_path).unwrap();
    assert_eq!(registry.list().unwrap().len(), 1);
    drop(registry);
    fs::remove_dir_all(&root).unwrap();
}

#[test]
fn orphan_directory_with_unverified_bytes_is_still_refused() {
    let root = temp_root("orphan-corrupt");
    let staged = stage(&root, &[("model.gguf", MODEL_A)]);
    let manifest = manifest("model-a", &[("model.gguf", MODEL_A)]);
    let registry = ModelRegistry::open_in_memory();
    let models_root = root.join("models");
    fs::create_dir_all(models_root.join("model-a")).unwrap();
    fs::write(models_root.join("model-a/model.gguf"), MODEL_B).unwrap();

    let err = registry
        .register(&manifest, &staged, &models_root)
        .expect_err("an orphan whose bytes do not verify must stay refused");
    assert!(matches!(err, RegistrationError::Io { .. }));
    assert!(registry.get("model-a").unwrap().is_none());
    fs::remove_dir_all(&root).unwrap();
}

#[cfg(unix)]
#[test]
fn symlinked_staged_file_is_refused() {
    let root = temp_root("symlink-staged");
    let staged = stage(&root, &[("model.gguf", MODEL_A)]);
    let manifest = manifest("model-a", &[("model.gguf", MODEL_A)]);
    let registry = ModelRegistry::open_in_memory();
    let models_root = root.join("models");
    // A link in the staged tree pointing outside the staging area must be
    // refused, never followed (SEC-007).
    let outside = root.join("outside.gguf");
    fs::write(&outside, MODEL_A).unwrap();
    fs::remove_file(staged.join("model.gguf")).unwrap();
    std::os::unix::fs::symlink(&outside, staged.join("model.gguf")).unwrap();

    let err = registry
        .register(&manifest, &staged, &models_root)
        .expect_err("a symlinked staged file must be refused");
    assert!(matches!(err, RegistrationError::Io { .. }));
    assert!(registry.list().unwrap().is_empty());
    assert!(!models_root.join("model-a").exists());
    fs::remove_dir_all(&root).unwrap();
}

#[test]
fn sweep_removes_only_aged_temp_directories() {
    let root = temp_root("sweep");
    let models_root = root.join("models");
    fs::create_dir_all(&models_root).unwrap();
    fs::create_dir_all(models_root.join(".tmp-a-1")).unwrap();
    fs::create_dir_all(models_root.join(".tmp-b-2")).unwrap();
    fs::create_dir_all(models_root.join("model-ready")).unwrap();
    let registry = ModelRegistry::open_in_memory();
    let now = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap()
        .as_millis() as u64;

    // Nothing is aged yet: fresh temp dirs survive.
    assert!(registry
        .sweep_temp(&models_root, now, 7 * 24 * 3600)
        .is_empty());
    assert!(models_root.join(".tmp-a-1").exists());

    // Eight days later both aged temp dirs are removed; non-temp dirs stay.
    let removed = registry.sweep_temp(&models_root, now + 8 * 24 * 3600 * 1000, 7 * 24 * 3600);
    assert_eq!(removed.len(), 2);
    assert!(removed.contains(&".tmp-a-1".to_string()));
    assert!(!models_root.join(".tmp-a-1").exists());
    assert!(models_root.join("model-ready").exists());
    fs::remove_dir_all(&root).unwrap();
}
