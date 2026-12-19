//! Observable-behavior tests for the registration-time model summary cache
//! (PR-024b; RT-ADM-002, NFR-P-007; design §3.1, §16 OD-7).

use std::fs;
use std::path::{Path, PathBuf};
use std::time::{Instant, SystemTime, UNIX_EPOCH};

use okaki_registration::{
    summary_digest, validate_summary, ManifestFile, ModelRegistry, ModelSummary, ReadyManifest,
    RegistrationError,
};

fn temp_root(name: &str) -> PathBuf {
    let mut root = std::env::temp_dir();
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap()
        .as_nanos();
    root.push(format!("okaki-summary-{name}-{nanos}"));
    fs::create_dir_all(&root).unwrap();
    root
}

fn sha256_hex(bytes: &[u8]) -> String {
    use sha2::{Digest, Sha256};
    let mut hasher = Sha256::new();
    hasher.update(bytes);
    format!("{:x}", hasher.finalize())
}

fn manifest(model_id: &str, bytes: &[u8]) -> ReadyManifest {
    ReadyManifest {
        model_id: model_id.to_string(),
        source_url: format!("hf:org/{model_id}@deadbeef"),
        immutable_revision: "deadbeef".to_string(),
        files: vec![ManifestFile {
            relative_path: "model.gguf".to_string(),
            sha256: sha256_hex(bytes),
            bytes: bytes.len() as u64,
        }],
        format: "gguf".to_string(),
        quantization: Some("Q4_K_M".to_string()),
        tokenizer_identity: "tok-v1".to_string(),
        chat_template_identity: "tpl-v1".to_string(),
        license_metadata: "MIT".to_string(),
        acquired_at_unix_ms: 1_700_000_000_000,
        tool_version: "0.0.0".to_string(),
    }
}

fn staged_model(root: &Path, model_id: &str, bytes: &[u8]) -> (ReadyManifest, PathBuf) {
    let staged = root.join(format!("staged-{model_id}"));
    fs::create_dir_all(&staged).unwrap();
    fs::write(staged.join("model.gguf"), bytes).unwrap();
    (manifest(model_id, bytes), staged)
}

fn summary(architecture: &str) -> ModelSummary {
    ModelSummary {
        architecture: architecture.to_string(),
        block_count: 32,
        embedding_length: 4096,
        vocabulary_size: 32_000,
        context_length: 4096,
        per_layer_weight_bytes: 256 * 1024 * 1024,
        non_layer_weight_bytes: 512 * 1024 * 1024,
    }
}

#[test]
fn summary_roundtrip_survives_reopen() {
    let root = temp_root("roundtrip");
    let db_path = root.join("registry.sqlite");
    let models_root = root.join("models");
    let (manifest, staged) = staged_model(&root, "model-a", b"tensor-bytes-A");

    let registry = ModelRegistry::open(&db_path).expect("open registry");
    registry
        .register(&manifest, &staged, &models_root)
        .expect("registration must succeed");
    assert!(registry.summary("model-a").unwrap().is_none());

    let expected = summary("llama");
    let cached = registry
        .put_summary("model-a", &expected)
        .expect("put_summary must succeed");
    assert_eq!(cached.model_id, "model-a");
    assert_eq!(cached.summary, expected);
    assert_eq!(cached.summary_digest, summary_digest(&expected).unwrap());

    drop(registry);
    let reopened = ModelRegistry::open(&db_path).expect("reopen registry");
    let stored = reopened
        .summary("model-a")
        .unwrap()
        .expect("summary must persist across reopen");
    assert_eq!(stored.summary, expected);
    assert_eq!(stored.summary_digest, cached.summary_digest);
    // Windows keeps the SQLite file locked while the connection lives.
    drop(reopened);

    fs::remove_dir_all(&root).unwrap();
}

#[test]
fn put_summary_refuses_unregistered_models_without_orphan_rows() {
    let root = temp_root("orphan");
    let registry = ModelRegistry::open_in_memory();
    let models_root = root.join("models");

    let error = registry
        .put_summary("never-registered", &summary("llama"))
        .expect_err("unregistered models must not receive cache entries");
    assert!(matches!(error, RegistrationError::SummaryInvalid { .. }));
    assert!(registry.summary("never-registered").unwrap().is_none());

    // Registration first, then the cache write, is accepted.
    let (manifest, staged) = staged_model(&root, "model-b", b"tensor-bytes-B");
    registry
        .register(&manifest, &staged, &models_root)
        .expect("registration must succeed");
    assert!(registry.put_summary("model-b", &summary("llama")).is_ok());

    fs::remove_dir_all(&root).unwrap();
}

#[test]
fn put_summary_is_idempotent_and_conflicts_on_changed_geometry() {
    let root = temp_root("idempotent");
    let registry = ModelRegistry::open_in_memory();
    let models_root = root.join("models");
    let (manifest, staged) = staged_model(&root, "model-c", b"tensor-bytes-C");
    registry
        .register(&manifest, &staged, &models_root)
        .expect("registration must succeed");

    let first = registry
        .put_summary("model-c", &summary("llama"))
        .expect("first cache write");
    let again = registry
        .put_summary("model-c", &summary("llama"))
        .expect("identical summary must be idempotent");
    assert_eq!(first.summary_digest, again.summary_digest);
    assert_eq!(first.cached_at_unix_ms, again.cached_at_unix_ms);

    let mut changed = summary("llama");
    changed.block_count = 64;
    let error = registry
        .put_summary("model-c", &changed)
        .expect_err("changed geometry must be refused");
    assert!(matches!(
        error,
        RegistrationError::SummaryConflict { ref model_id } if model_id == "model-c"
    ));
    // The original cached summary is untouched after the refusal.
    assert_eq!(
        registry.summary("model-c").unwrap().unwrap().summary,
        summary("llama")
    );

    fs::remove_dir_all(&root).unwrap();
}

#[test]
fn validate_summary_rejects_empty_or_zeroed_geometry() {
    assert!(validate_summary(&summary("llama")).is_ok());

    let mut bad = summary("llama");
    bad.architecture = String::new();
    assert!(validate_summary(&bad).is_err(), "empty architecture");
    bad = summary("llama");
    bad.architecture = "x".repeat(129);
    assert!(validate_summary(&bad).is_err(), "oversized architecture");

    for field in [
        "block_count",
        "embedding_length",
        "vocabulary_size",
        "context_length",
    ] {
        let mut bad = summary("llama");
        match field {
            "block_count" => bad.block_count = 0,
            "embedding_length" => bad.embedding_length = 0,
            "vocabulary_size" => bad.vocabulary_size = 0,
            _ => bad.context_length = 0,
        }
        assert!(validate_summary(&bad).is_err(), "zero {field}");
    }

    let mut bad = summary("llama");
    bad.per_layer_weight_bytes = 0;
    assert!(validate_summary(&bad).is_err(), "zero per-layer bytes");
    let mut zero_non_layer = summary("llama");
    zero_non_layer.non_layer_weight_bytes = 0;
    assert!(
        validate_summary(&zero_non_layer).is_ok(),
        "zero non-layer bytes is a legitimate layout"
    );
}

#[test]
fn summary_lookup_is_case_insensitive_and_stores_the_canonical_id() {
    let root = temp_root("case");
    let registry = ModelRegistry::open_in_memory();
    let models_root = root.join("models");
    let (manifest, staged) = staged_model(&root, "Model-C", b"tensor-bytes-C");
    registry
        .register(&manifest, &staged, &models_root)
        .expect("registration must succeed");

    let cached = registry
        .put_summary("model-c", &summary("llama"))
        .expect("case-variant lookup must resolve the canonical row");
    assert_eq!(cached.model_id, "Model-C");
    assert!(registry.summary("MODEL-C").unwrap().is_some());

    fs::remove_dir_all(&root).unwrap();
}

/// NFR-P-007 evidence: admission's indexed summary read stays far inside
/// the 10 s dry-run budget at realistic registry scale. The measured wall
/// time is printed (run with `--nocapture`) and recorded in the PR body.
#[test]
fn admission_summary_lookups_meet_nfr_p_007_budget() {
    const MODEL_COUNT: usize = 1_000;
    let root = temp_root("nfr-p-007");
    let db_path = root.join("registry.sqlite");
    let models_root = root.join("models");

    let registry = ModelRegistry::open(&db_path).expect("open registry");
    for index in 0..MODEL_COUNT {
        let model_id = format!("model-{index:04}");
        let (manifest, staged) = staged_model(&root, &model_id, b"tensor-bytes");
        registry
            .register(&manifest, &staged, &models_root)
            .expect("registration must succeed");
        registry
            .put_summary(&model_id, &summary("llama"))
            .expect("summary cache write must succeed");
    }
    drop(registry);

    // Cold reopen: the admission dry run finds only the on-disk registry,
    // so the lookup path must not depend on warm state.
    let registry = ModelRegistry::open(&db_path).expect("reopen registry");
    let started = Instant::now();
    let mut found = 0;
    for index in 0..MODEL_COUNT {
        let model_id = format!("model-{index:04}");
        if registry.summary(&model_id).unwrap().is_some() {
            found += 1;
        }
    }
    let elapsed = started.elapsed();
    assert_eq!(found, MODEL_COUNT, "every indexed summary must be found");
    println!(
        "NFR-P-007 measurement: {MODEL_COUNT} indexed summary lookups on a \
         {MODEL_COUNT}-model registry took {elapsed:?} \
         ({:?} per lookup)",
        elapsed / MODEL_COUNT as u32
    );
    assert!(
        elapsed.as_secs() < 10,
        "admission summary reads must stay inside the NFR-P-007 10 s budget"
    );

    // Windows keeps the SQLite file locked while the connection lives.
    drop(registry);
    fs::remove_dir_all(&root).unwrap();
}
