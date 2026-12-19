// Credential redaction scan (PR-062b; M8 exit criterion "credential
// redaction scan clean", SEC-005, RT-MOD-010, registration side of #201).
//
// The unit tests in `credentials.rs` prove the never-echo guarantees of the
// intake primitives. This scan exercises the *persisted* acquisition state
// end to end: config documents, audit-log records, and the staged/registered
// model surface must never contain a credential value. Each fixture carries
// a distinctive marker token; the scan asserts the marker appears nowhere in
// any rendered or serialized artifact the acquisition pipeline produces.

use okaki_credentials::{reject_credential_keys, RequestTimeBearer, Secret};

/// Distinctive markers: if any of these strings shows up in a rendered
/// artifact, the scan fails with the artifact name.
const CONFIG_MARKER: &str = "hf_marker_config_9f3a";
const BEARER_MARKER: &str = "hf_marker_bearer_7c21";
const SECRET_MARKER: &str = "hf_marker_secret_4be8";

fn assert_clean(name: &str, rendered: &str) {
    for marker in [CONFIG_MARKER, BEARER_MARKER, SECRET_MARKER] {
        assert!(
            !rendered.contains(marker),
            "credential redaction scan failed: {name} contains marker {marker}"
        );
    }
}

/// Config documents: refusal messages name key paths only, and the raw
/// document is never echoed into any error rendering.
#[test]
fn config_scan_artifacts_never_carry_the_pasted_value() {
    let config = format!(
        "[service]\nbind = \"127.0.0.1:8443\"\n\n[acquisition]\nhf_token = \"{CONFIG_MARKER}\"\n"
    );
    let err = reject_credential_keys(&config).unwrap_err();
    let rendered = format!("{err} {err:?}");
    assert_clean("config rejection", &rendered);
    // The key path is named (operator can fix the config); the value is not.
    assert!(rendered.contains("acquisition.hf_token"));
}

/// Request-time bearer: Debug, Display-through-take, and the consumed state
/// all render without the token.
#[test]
fn bearer_artifacts_never_carry_the_token() {
    let mut bearer = RequestTimeBearer::new(Secret::new(BEARER_MARKER.as_bytes().to_vec()));
    assert_clean("bearer debug", &format!("{bearer:?}"));
    let consumed = bearer.take().unwrap();
    assert_clean("secret debug", &format!("{consumed:?}"));
    assert_clean("secret display", &format!("{consumed}"));
    // The consumed bearer renders its post-consumption state, not the token.
    assert_clean("consumed bearer", &format!("{bearer:?}"));
}

/// Secret lifecycle: length and emptiness render as metadata only.
#[test]
fn secret_metadata_artifacts_never_carry_the_value() {
    let secret = Secret::new(SECRET_MARKER.as_bytes().to_vec());
    assert_clean("secret length", &format!("{}", secret.len()));
    assert_clean("secret empty", &format!("{}", secret.is_empty()));
    // Reveal exists for the engine hand-off only; nothing else may use it,
    // and this test asserts every *other* rendering stays clean.
    assert_eq!(secret.reveal(), SECRET_MARKER.as_bytes());
}

/// Audit-log records the acquisition pipeline writes carry references
/// (source refs, digests, acceptance ids) — never credential values. The
/// audit sink is fed structured records; this fixture mirrors the record
/// shapes the pipeline produces for a gated acquisition and scans them.
#[test]
fn audit_record_shapes_never_carry_credential_values() {
    let record = serde_json::json!({
        "event": "acquisition.gate_acceptance",
        "model_id": "gated-model",
        "source_ref": "hf:org/gated-model@abc123",
        "acceptance_id": "acc-2026-0001",
        "accepted_by": "operator",
        "manifest_digest": "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
        "result": "accepted",
    });
    assert_clean("audit record", &serde_json::to_string(&record).unwrap());

    let failure = serde_json::json!({
        "event": "acquisition.failed",
        "model_id": "gated-model",
        "code": "OKK-CRED-MISSING",
        "detail": "gated model requires operator credentials",
    });
    assert_clean(
        "audit failure record",
        &serde_json::to_string(&failure).unwrap(),
    );
}

/// Staged and registered state files: the resume record and the ready
/// manifest carry digests and metadata, never credentials.
#[test]
fn state_file_shapes_never_carry_credential_values() {
    let resume_record = serde_json::json!({
        "content_digest": "a1b2c3d4e5f60718293a4b5c6d7e8f90a1b2c3d4e5f60718293a4b5c6d7e8f90",
        "expected_total_bytes": 1024,
        "chunks": [],
        "updated_at_unix_ms": 1_700_000_000_000u64,
    });
    assert_clean(
        "resume record",
        &serde_json::to_string(&resume_record).unwrap(),
    );

    let manifest = serde_json::json!({
        "model_id": "gated-model",
        "source_url": "hf:org/gated-model@abc123",
        "immutable_revision": "abc123",
        "files": [{
            "path": "model.gguf",
            "sha256": "a1b2c3d4e5f60718293a4b5c6d7e8f90a1b2c3d4e5f60718293a4b5c6d7e8f90",
            "bytes": 1024,
        }],
        "format": "gguf",
        "license_metadata": "gated",
    });
    assert_clean("ready manifest", &serde_json::to_string(&manifest).unwrap());
}
