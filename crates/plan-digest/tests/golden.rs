//! Deterministic golden vectors for plan and hardware-snapshot digests
//! (PR-030 required tests 1–3; M4 exit criterion: digests byte-identical
//! across runs, processes, and platforms).
//!
//! This integration test compiles and runs as its own process, separate
//! from the library unit tests. The pinned canonical strings and digests
//! below were cross-verified independently with Python `hashlib`
//! (SHA-256 over the UTF-8 canonical bytes); re-derivation procedure in
//! docs/canonical-json.md §4.

use okaki_plan_digest::{
    canonical_digest, canonical_json, canonical_json_from_str, HardwareSnapshotInput,
    PlanDigestInput,
};

const PLAN1_CANONICAL: &str = concat!(
    r#"{"backend_route":"cuda-cublaslt","#,
    r#""capability_matrix_revision":"0.1.0","#,
    r#""context_limit":4096,"#,
    r#""hardware_snapshot_digest":"3f7ab9c1d2e4b6a8f0e2c4a6b8d0f2e4c6a8b0d2f4e6a8c0b2d4f6e8a1c3b5d7","#,
    r#""kv_format":"f16","#,
    r#""micro_batch":1,"#,
    r#""model_revision":"hf:okaki/test-model-8b@gguf-9f2c1ab","#,
    r#""runtime_profile":"EXACT","#,
    r#""slots":4}"#
);
const PLAN1_DIGEST: &str = "985e27592b9c518c7930c5a5c56763e7a5e9ddbace1b6ddd75aa7a8919c4e88f";

const PLAN2_CANONICAL: &str = concat!(
    r#"{"backend_route":"cuda-cublaslt","#,
    r#""capability_matrix_revision":"0.2.0-rc1","#,
    r#""context_limit":32768,"#,
    r#""hardware_snapshot_digest":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","#,
    r#""kv_format":"q8_0","#,
    r#""micro_batch":2,"#,
    r#""model_revision":"local:qwen2.5-7b-instruct@q4_k_m-77aa01","#,
    r#""runtime_profile":"BEST_EFFORT","#,
    r#""slots":1}"#
);
const PLAN2_DIGEST: &str = "e6ca52560888ad543be33cb73d6a6e4308ec59589332bbd423e5cbd41c0ad205";

const HW_CANONICAL: &str = concat!(
    r#"{"compute_capability":"8.6","#,
    r#""driver_version":"560.94","#,
    r#""gpu_uuid":"GPU-2f14a5b1-c3d6-4a7e-9b02-1d8e5f6a7b3c","#,
    r#""total_memory_bytes":25769803776}"#
);
const HW_DIGEST: &str = "3504e56dc60913b67141fdca62b4a89acc2e7cef84da36f40314d3af21f6bf1b";

fn plan1() -> PlanDigestInput {
    PlanDigestInput {
        model_revision: "hf:okaki/test-model-8b@gguf-9f2c1ab".into(),
        runtime_profile: "EXACT".into(),
        hardware_snapshot_digest:
            "3f7ab9c1d2e4b6a8f0e2c4a6b8d0f2e4c6a8b0d2f4e6a8c0b2d4f6e8a1c3b5d7".into(),
        capability_matrix_revision: "0.1.0".into(),
        kv_format: "f16".into(),
        slots: 4,
        context_limit: 4096,
        micro_batch: 1,
        backend_route: "cuda-cublaslt".into(),
    }
}

fn plan2() -> PlanDigestInput {
    PlanDigestInput {
        model_revision: "local:qwen2.5-7b-instruct@q4_k_m-77aa01".into(),
        runtime_profile: "BEST_EFFORT".into(),
        hardware_snapshot_digest:
            "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef".into(),
        capability_matrix_revision: "0.2.0-rc1".into(),
        kv_format: "q8_0".into(),
        slots: 1,
        context_limit: 32768,
        micro_batch: 2,
        backend_route: "cuda-cublaslt".into(),
    }
}

fn hardware() -> HardwareSnapshotInput {
    HardwareSnapshotInput {
        compute_capability: "8.6".into(),
        driver_version: "560.94".into(),
        gpu_uuid: "GPU-2f14a5b1-c3d6-4a7e-9b02-1d8e5f6a7b3c".into(),
        total_memory_bytes: 25_769_803_776,
    }
}

/// Required test 1: same plan → same digest, pinned across processes.
#[test]
fn golden_plan_vectors_match_pinned_canonical_bytes_and_digests() {
    for (input, canonical, digest) in [
        (plan1(), PLAN1_CANONICAL, PLAN1_DIGEST),
        (plan2(), PLAN2_CANONICAL, PLAN2_DIGEST),
    ] {
        let document = input.canonical_document().expect("valid input");
        assert_eq!(
            canonical_json(&document),
            canonical.as_bytes(),
            "canonical bytes must match the pinned vector"
        );
        assert_eq!(
            input.plan_digest().expect("valid input"),
            digest,
            "digest must match the pinned vector"
        );
        // Repeated computation in this process is stable.
        assert_eq!(input.plan_digest().expect("valid input"), digest);
    }
}

/// Required test 1: hardware snapshot golden vector.
#[test]
fn golden_hardware_vector_matches_pinned_canonical_bytes_and_digest() {
    let snapshot = hardware();
    assert_eq!(
        canonical_json(&snapshot.canonical_document().expect("valid input")),
        HW_CANONICAL.as_bytes()
    );
    assert_eq!(
        snapshot.hardware_snapshot_digest().expect("valid input"),
        HW_DIGEST
    );
}

/// Required test 2 (negative test): key order, whitespace, and number
/// syntax differences do not change the digest; semantic changes do.
#[test]
fn textual_variants_with_equal_semantics_collapse_to_one_digest() {
    // Unsorted keys, compact.
    let compact_unsorted = concat!(
        r#"{"slots":4,"model_revision":"hf:okaki/test-model-8b@gguf-9f2c1ab","#,
        r#""runtime_profile":"EXACT","#,
        r#""hardware_snapshot_digest":"3f7ab9c1d2e4b6a8f0e2c4a6b8d0f2e4c6a8b0d2f4e6a8c0b2d4f6e8a1c3b5d7","#,
        r#""capability_matrix_revision":"0.1.0","kv_format":"f16","#,
        r#""context_limit":4096,"micro_batch":1,"backend_route":"cuda-cublaslt"}"#
    );
    // Pretty-printed with arbitrary whitespace and newlines.
    let pretty = r#"{
      "backend_route" : "cuda-cublaslt",
      "capability_matrix_revision": "0.1.0",
      "context_limit": 4096,
      "hardware_snapshot_digest": "3f7ab9c1d2e4b6a8f0e2c4a6b8d0f2e4c6a8b0d2f4e6a8c0b2d4f6e8a1c3b5d7",
      "kv_format": "f16",
      "micro_batch": 1,
      "model_revision": "hf:okaki/test-model-8b@gguf-9f2c1ab",
      "runtime_profile": "EXACT",
      "slots": 4
    }"#;
    // Alternate number syntax: 4 == 4.0 == 4e0, 4096 == 4.096e3, 1 == 1e0.
    let alternate_numbers = r#"{"backend_route":"cuda-cublaslt","capability_matrix_revision":"0.1.0","context_limit":4.096e3,"hardware_snapshot_digest":"3f7ab9c1d2e4b6a8f0e2c4a6b8d0f2e4c6a8b0d2f4e6a8c0b2d4f6e8a1c3b5d7","kv_format":"f16","micro_batch":1e0,"model_revision":"hf:okaki/test-model-8b@gguf-9f2c1ab","runtime_profile":"EXACT","slots":4.0}"#;

    for text in [compact_unsorted, pretty, alternate_numbers] {
        assert_eq!(
            canonical_json_from_str(text).expect("valid JSON text"),
            PLAN1_CANONICAL.as_bytes(),
            "text variant must canonicalize to the pinned bytes"
        );
    }
    // Digest-level equivalence for every variant.
    for text in [compact_unsorted, pretty, alternate_numbers] {
        let value: serde_json::Value = serde_json::from_str(text).expect("valid JSON text");
        assert_eq!(canonical_digest(&value), PLAN1_DIGEST);
    }
}

/// Required test 2 (negative test): every semantic field change moves the
/// digest (RT-ADM-007 invalidation surface).
#[test]
fn semantic_changes_change_the_digest() {
    let base = plan1().plan_digest().expect("valid input");
    let mutations = [
        PlanDigestInput {
            model_revision: "hf:okaki/test-model-8b@gguf-9f2c1ac".into(),
            ..plan1()
        },
        PlanDigestInput {
            runtime_profile: "PERFORMANCE".into(),
            ..plan1()
        },
        PlanDigestInput {
            hardware_snapshot_digest:
                "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef".into(),
            ..plan1()
        },
        PlanDigestInput {
            capability_matrix_revision: "0.1.1".into(),
            ..plan1()
        },
        PlanDigestInput {
            kv_format: "q8_0".into(),
            ..plan1()
        },
        PlanDigestInput {
            slots: 3,
            ..plan1()
        },
        PlanDigestInput {
            context_limit: 2048,
            ..plan1()
        },
        PlanDigestInput {
            micro_batch: 2,
            ..plan1()
        },
        PlanDigestInput {
            backend_route: "cuda-fallback".into(),
            ..plan1()
        },
    ];
    for mutated in mutations {
        assert_ne!(
            mutated.plan_digest().expect("valid input"),
            base,
            "semantic change must change the digest"
        );
    }
}

/// PR #173 review regression: spellings of the same real number, and the
/// canonical bytes re-parsed a second time, must hash identically
/// (docs/canonical-json.md §1 rule 6; correctly-rounded decimal parsing).
#[test]
fn equal_decimal_spellings_and_reparsed_bytes_hash_identically() {
    for text in [
        "0.9999999999999999",
        "0.99999999999999990",
        "9.999999999999999e-1",
    ] {
        let bytes = canonical_json_from_str(text).expect("valid JSON text");
        assert_eq!(
            bytes, b"0.9999999999999999",
            "spelling {text} must render fixed"
        );
        let value: serde_json::Value = serde_json::from_str(text).expect("valid JSON text");
        let reparsed: serde_json::Value =
            serde_json::from_slice(&bytes).expect("canonical bytes must re-parse");
        assert_eq!(canonical_digest(&value), canonical_digest(&reparsed));
    }
}

/// PR #173 review regression: integer literals just past the native limits
/// are rejected fail-closed instead of collapsing distinct integers onto
/// one digest (docs/canonical-json.md §1 rule 6).
#[test]
fn integer_literals_just_past_native_limits_are_rejected() {
    for text in [
        "18446744073709551617", // u64::MAX + 1
        "-9223372036854775809", // i64::MIN - 1
        "99999999999999999999999999",
    ] {
        assert!(
            canonical_json_from_str(text).is_err(),
            "{text} must be rejected instead of silently rounded"
        );
    }
    // The native boundary values themselves stay exact.
    assert_eq!(
        canonical_json_from_str("18446744073709551615").expect("u64::MAX is exact"),
        b"18446744073709551615"
    );
    assert_eq!(
        canonical_json_from_str("-9223372036854775808").expect("i64::MIN is exact"),
        b"-9223372036854775808"
    );
}

/// Required test 3: hardware snapshot stabilization — the digest is stable
/// for reproducible fields and every included field is digest-relevant.
#[test]
fn hardware_snapshot_is_stable_and_field_selective() {
    let base = hardware().hardware_snapshot_digest().expect("valid input");
    assert_eq!(base, HW_DIGEST);
    assert_eq!(
        hardware().hardware_snapshot_digest().expect("valid input"),
        base,
        "re-sampling reproducible fields must not move the digest"
    );

    let mutations = [
        HardwareSnapshotInput {
            compute_capability: "8.9".into(),
            ..hardware()
        },
        HardwareSnapshotInput {
            driver_version: "561.09".into(),
            ..hardware()
        },
        HardwareSnapshotInput {
            gpu_uuid: "GPU-99999999-0000-0000-0000-000000000000".into(),
            ..hardware()
        },
        HardwareSnapshotInput {
            total_memory_bytes: 25_769_803_775,
            ..hardware()
        },
    ];
    for mutated in mutations {
        assert_ne!(
            mutated.hardware_snapshot_digest().expect("valid input"),
            base,
            "each included field must be digest-relevant"
        );
    }
}
