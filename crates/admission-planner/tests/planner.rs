//! Planner-level tests for PR-031: acceptance scenarios AC-003..AC-006,
//! RT-MEM-007 (MANUAL), digest reproducibility (RT-ADM-003), and the
//! NFR-P-007 latency bound on an indexed-manifest-sized request.

use okaki_admission_planner::{
    evaluate_plan, evaluate_plan_at, DryRunRequest, PlannerError, BACKEND_ROUTE_CPU,
    BACKEND_ROUTE_CUDA, BACKEND_ROUTE_NONE, EXECUTION_CLASS_CPU_RAM, EXECUTION_CLASS_FULL_GPU,
    EXECUTION_CLASS_GPU_RAM_HYBRID, EXECUTION_CLASS_NOT_RUNNABLE, LIMITING_RESOURCE_GPU_MEMORY,
    LIMITING_RESOURCE_HOST_MEMORY,
};
use std::time::{SystemTime, UNIX_EPOCH};

const GIB: u64 = 1024 * 1024 * 1024;
const MIB: u64 = 1024 * 1024;
fn fixed_time() -> SystemTime {
    UNIX_EPOCH + std::time::Duration::from_secs(1_765_940_645)
}

fn base_request() -> DryRunRequest {
    DryRunRequest {
        model_id: "test-model".to_string(),
        model_revision: "rev-0001".to_string(),
        runtime_profile: "EXACT".to_string(),
        slots: 2,
        context_limit_tokens: 4096,
        kv_format: "q8_0".to_string(),
        micro_batch: 1,
        capability_matrix_revision: "cm-2026.01".to_string(),
        total_layers: 32,
        per_layer_weight_bytes: 256 * MIB,
        non_layer_weight_bytes: GIB,
        kv_bytes_per_slot_token: 64 * 1024,
        hidden_size: 4096,
        vocab_size: 32_000,
        compute_capability: "8.6".to_string(),
        driver_version: "560.94".to_string(),
        gpu_uuid: "GPU-3090-test".to_string(),
        total_memory_bytes: 24 * GIB,
        available_host_memory_bytes: 32 * GIB,
        external_committed_bytes: 0,
        display_used_bytes: Some(GIB),
        manual_gpu_layers: None,
    }
}

// --- AC-003: everything fits on the GPU -> FULL_GPU --------------------

#[test]
fn full_gpu_when_budget_fits() {
    let plan = evaluate_plan_at(&base_request(), fixed_time()).unwrap();
    assert_eq!(plan.execution_class, EXECUTION_CLASS_FULL_GPU);
    assert_eq!(plan.backend, BACKEND_ROUTE_CUDA);
    assert_eq!(plan.gpu_layers, 32);
    assert_eq!(plan.cpu_layers, 0);
    assert!(plan.limiting_resource.is_none());
    assert!(plan.warnings.is_empty());
    assert!(plan.estimated_peak_vram_bytes <= 24 * GIB);
    assert_eq!(plan.kv_cache_bytes, 2 * 4096 * 64 * 1024);
    assert_eq!(plan.created_at, "2025-12-17T03:04:05.000000000Z");
}

// --- AC-004: model exceeds VRAM but fits hybrid -> GPU_RAM_HYBRID ------

#[test]
fn hybrid_when_partial_offload_fits() {
    let mut req = base_request();
    req.total_layers = 64;
    req.total_memory_bytes = 20 * GIB;
    let plan = evaluate_plan_at(&req, fixed_time()).unwrap();
    assert_eq!(plan.execution_class, EXECUTION_CLASS_GPU_RAM_HYBRID);
    assert_eq!(plan.backend, BACKEND_ROUTE_CUDA);
    assert!(plan.gpu_layers < 64 && plan.gpu_layers > 0);
    assert_eq!(plan.cpu_layers, 64 - plan.gpu_layers);
    assert!(plan.limiting_resource.is_none());
}

// --- AC-005: exceeds VRAM, fits host RAM -> CPU_RAM --------------------

#[test]
fn cpu_ram_when_vram_too_small_but_host_fits() {
    let mut req = base_request();
    req.total_memory_bytes = 4 * GIB;
    let plan = evaluate_plan_at(&req, fixed_time()).unwrap();
    assert_eq!(plan.execution_class, EXECUTION_CLASS_CPU_RAM);
    assert_eq!(plan.backend, BACKEND_ROUTE_CPU);
    assert_eq!(plan.gpu_layers, 0);
    assert_eq!(plan.cpu_layers, 32);
    assert_eq!(plan.estimated_peak_vram_bytes, 0);
    assert!(plan.estimated_peak_ram_bytes <= 32 * GIB);
    assert!(plan.limiting_resource.is_none());
}

// --- AC-006: nothing fits -> NOT_RUNNABLE with remediation -------------

#[test]
fn not_runnable_reports_host_memory_and_slot_remediation() {
    let mut req = base_request();
    req.available_host_memory_bytes = 64 * GIB;
    req.kv_bytes_per_slot_token = 8 * MIB; // KV dominates: 2*4096*8MiB = 64 GiB
    let plan = evaluate_plan_at(&req, fixed_time()).unwrap();
    assert_eq!(plan.execution_class, EXECUTION_CLASS_NOT_RUNNABLE);
    assert_eq!(plan.backend, BACKEND_ROUTE_NONE);
    assert_eq!(plan.gpu_layers, 0);
    assert_eq!(plan.cpu_layers, 32);
    assert_eq!(plan.limiting_resource, Some(LIMITING_RESOURCE_HOST_MEMORY));
    assert_eq!(plan.warnings.len(), 1);
    let w = &plan.warnings[0];
    assert_eq!(w.suggestion_kind, "reduce_slots");
    assert_eq!(w.field, "slots");
    assert_eq!(w.target_value, "1");
}

#[test]
fn not_runnable_falls_back_to_context_remediation() {
    let mut req = base_request();
    req.slots = 1; // slots already minimal
    req.context_limit_tokens = 1_048_576;
    req.kv_bytes_per_slot_token = 64 * MIB; // KV = 64 GiB
    let plan = evaluate_plan_at(&req, fixed_time()).unwrap();
    assert_eq!(plan.execution_class, EXECUTION_CLASS_NOT_RUNNABLE);
    assert_eq!(plan.warnings.len(), 1);
    assert_eq!(plan.warnings[0].suggestion_kind, "reduce_context");
    assert_eq!(plan.warnings[0].field, "context_limit_tokens");
}

#[test]
fn not_runnable_without_safe_remediation_has_empty_warnings() {
    let mut req = base_request();
    req.per_layer_weight_bytes = 8 * GIB; // weights alone dwarf host RAM
    req.slots = 1;
    req.context_limit_tokens = 1;
    let plan = evaluate_plan_at(&req, fixed_time()).unwrap();
    assert_eq!(plan.execution_class, EXECUTION_CLASS_NOT_RUNNABLE);
    assert!(plan.warnings.is_empty(), "no safe remediation exists");
    assert_eq!(plan.limiting_resource, Some(LIMITING_RESOURCE_HOST_MEMORY));
}

// --- RT-MEM-007: MANUAL placement ---------------------------------------

#[test]
fn manual_placement_is_classified_by_the_pinned_layer_count() {
    let mut req = base_request();
    req.runtime_profile = "MANUAL".to_string();
    req.manual_gpu_layers = Some(8);
    req.total_memory_bytes = 8 * GIB;
    let plan = evaluate_plan_at(&req, fixed_time()).unwrap();
    assert_eq!(plan.execution_class, EXECUTION_CLASS_GPU_RAM_HYBRID);
    assert_eq!(plan.gpu_layers, 8);
    assert_eq!(plan.cpu_layers, 24);
}

#[test]
fn manual_full_placement_is_full_gpu() {
    let mut req = base_request();
    req.runtime_profile = "MANUAL".to_string();
    req.manual_gpu_layers = Some(32);
    let plan = evaluate_plan_at(&req, fixed_time()).unwrap();
    assert_eq!(plan.execution_class, EXECUTION_CLASS_FULL_GPU);
}

#[test]
fn manual_infeasible_placement_is_not_runnable_with_gpu_memory() {
    let mut req = base_request();
    req.runtime_profile = "MANUAL".to_string();
    req.manual_gpu_layers = Some(32);
    req.total_memory_bytes = 2 * GIB;
    let plan = evaluate_plan_at(&req, fixed_time()).unwrap();
    assert_eq!(plan.execution_class, EXECUTION_CLASS_NOT_RUNNABLE);
    assert_eq!(plan.limiting_resource, Some(LIMITING_RESOURCE_GPU_MEMORY));
    assert_eq!(plan.gpu_layers, 32);
    assert!(plan.warnings.is_empty());
}

#[test]
fn manual_requires_an_explicit_in_range_layer_count() {
    let mut req = base_request();
    req.runtime_profile = "MANUAL".to_string();
    req.manual_gpu_layers = None;
    let err = evaluate_plan(&req).unwrap_err();
    assert!(matches!(err, PlannerError::ManualPlacementInvalid { .. }));

    req.manual_gpu_layers = Some(33);
    let err = evaluate_plan(&req).unwrap_err();
    assert!(matches!(err, PlannerError::ManualPlacementInvalid { .. }));

    // 0 is a valid (CPU-only) MANUAL placement.
    req.manual_gpu_layers = Some(0);
    req.total_memory_bytes = 4 * GIB;
    let plan = evaluate_plan(&req).unwrap();
    assert_eq!(plan.execution_class, EXECUTION_CLASS_CPU_RAM);
}

// --- Fail-closed validation ---------------------------------------------

#[test]
fn validation_rejects_bad_requests() {
    let mut req = base_request();
    req.slots = 0;
    assert!(matches!(
        evaluate_plan(&req),
        Err(PlannerError::OutOfRange { field: "slots", .. })
    ));

    req = base_request();
    req.model_revision = String::new();
    assert!(matches!(
        evaluate_plan(&req),
        Err(PlannerError::EmptyField {
            field: "model_revision"
        })
    ));

    req = base_request();
    req.runtime_profile = "TURBO".to_string();
    assert!(matches!(
        evaluate_plan(&req),
        Err(PlannerError::UnknownRuntimeProfile { .. })
    ));

    req = base_request();
    req.total_memory_bytes = 0;
    assert!(matches!(
        evaluate_plan(&req),
        Err(PlannerError::OutOfRange { .. })
    ));
}

#[test]
fn unknown_json_fields_are_rejected() {
    let json = r#"{
        "model_id": "m", "model_revision": "r", "runtime_profile": "EXACT",
        "slots": 1, "context_limit_tokens": 128, "kv_format": "q8_0",
        "micro_batch": 1, "capability_matrix_revision": "cm",
        "total_layers": 4, "per_layer_weight_bytes": 1048576,
        "non_layer_weight_bytes": 0, "kv_bytes_per_slot_token": 1024,
        "hidden_size": 64, "vocab_size": 1000,
        "compute_capability": "8.6", "driver_version": "1", "gpu_uuid": "g",
        "total_memory_bytes": 1073741824, "available_host_memory_bytes": 1073741824,
        "typo_field": 7
    }"#;
    let parsed: Result<DryRunRequest, _> = serde_json::from_str(json);
    assert!(parsed.is_err(), "deny_unknown_fields must reject typos");
}

#[test]
fn optional_usage_fields_default_fail_safe() {
    let json = r#"{
        "model_id": "m", "model_revision": "r", "runtime_profile": "EXACT",
        "slots": 1, "context_limit_tokens": 128, "kv_format": "q8_0",
        "micro_batch": 1, "capability_matrix_revision": "cm",
        "total_layers": 4, "per_layer_weight_bytes": 1048576,
        "non_layer_weight_bytes": 0, "kv_bytes_per_slot_token": 1024,
        "hidden_size": 64, "vocab_size": 1000,
        "compute_capability": "8.6", "driver_version": "1", "gpu_uuid": "g",
        "total_memory_bytes": 8589934592, "available_host_memory_bytes": 8589934592
    }"#;
    let req: DryRunRequest = serde_json::from_str(json).unwrap();
    assert_eq!(req.external_committed_bytes, 0);
    assert_eq!(req.display_used_bytes, None);
    let plan = evaluate_plan_at(&req, fixed_time()).unwrap();
    assert_eq!(
        plan.execution_class, EXECUTION_CLASS_FULL_GPU,
        "small model with default display reserve still fits 8 GiB VRAM"
    );
}

// --- Digest reproducibility (RT-ADM-003) --------------------------------

#[test]
fn digests_are_byte_identical_across_runs() {
    let req = base_request();
    let first = evaluate_plan_at(&req, fixed_time()).unwrap();
    let second = evaluate_plan_at(&req, fixed_time()).unwrap();
    assert_eq!(first.plan_digest, second.plan_digest);
    assert_eq!(
        first.hardware_snapshot_digest,
        second.hardware_snapshot_digest
    );
    assert_ne!(
        first.plan_id, second.plan_id,
        "plan_id is volatile per evaluation, unlike the digest"
    );
    assert!(first
        .plan_digest
        .chars()
        .all(|c| c.is_ascii_hexdigit() && !c.is_uppercase()));
    assert_eq!(first.plan_digest.len(), 64);
    assert_eq!(first.hardware_snapshot_digest.len(), 64);
}

#[test]
fn golden_digests_are_pinned() {
    let req = base_request();
    let plan = evaluate_plan_at(&req, fixed_time()).unwrap();
    // Pinned from a previous run; they only change if the canonical-JSON
    // field lists (docs/canonical-json.md §2-§3) or the route identifiers
    // change, which is exactly what this gate must catch.
    assert_eq!(
        plan.hardware_snapshot_digest,
        "670b746e6271a841bfa6d7e5e72c996d54bd7ef226f42397da181bae1232ecae"
    );
    assert_eq!(
        plan.plan_digest,
        "4367a4c2af236a3548129288273c116a1e37ab68c9a4063b720076da2c12496c"
    );
}

#[test]
fn digest_tracks_identity_inputs_only() {
    let req = base_request();
    let baseline = evaluate_plan_at(&req, fixed_time()).unwrap();
    let mut changed = req.clone();
    changed.external_committed_bytes = 16 * GIB; // observed usage: not plan identity
    let after = evaluate_plan_at(&changed, fixed_time()).unwrap();
    assert_eq!(baseline.plan_digest, after.plan_digest);

    changed = req.clone();
    changed.model_revision = "rev-0002".to_string();
    let after = evaluate_plan_at(&changed, fixed_time()).unwrap();
    assert_ne!(baseline.plan_digest, after.plan_digest);
}

// --- Appendix A.3 shape --------------------------------------------------

#[test]
fn response_has_exactly_the_a3_keys() {
    let plan = evaluate_plan(&base_request()).unwrap();
    let value = serde_json::to_value(&plan).unwrap();
    let mut keys: Vec<&String> = value.as_object().unwrap().keys().collect();
    keys.sort();
    assert_eq!(
        keys,
        vec![
            "backend",
            "capability_matrix_revision",
            "context_limit_tokens",
            "cpu_layers",
            "created_at",
            "estimated_peak_ram_bytes",
            "estimated_peak_vram_bytes",
            "execution_class",
            "gpu_layers",
            "hardware_snapshot_digest",
            "kv_cache_bytes",
            "limiting_resource",
            "model_revision",
            "plan_digest",
            "plan_id",
            "quality_changes",
            "runtime_profile",
            "slots",
            "warnings",
            "workspace_bytes",
        ]
    );
    assert!(value["limiting_resource"].is_null(), "accepted plan: null");
    assert_eq!(value["quality_changes"], serde_json::json!([]));
}

// --- NFR-P-007: latency bound on an indexed-manifest-sized request ------

#[test]
fn evaluates_large_manifest_well_under_ten_seconds() {
    let mut req = base_request();
    req.total_layers = 2000; // well beyond indexed-manifest scale
    req.per_layer_weight_bytes = 64 * MIB;
    req.kv_bytes_per_slot_token = 8 * 1024;
    req.slots = 8;
    req.context_limit_tokens = 32_768;
    req.available_host_memory_bytes = 256 * GIB;
    let start = std::time::Instant::now();
    let plan = evaluate_plan(&req).unwrap();
    let elapsed = start.elapsed();
    assert_ne!(plan.execution_class, EXECUTION_CLASS_NOT_RUNNABLE);
    assert!(
        elapsed < std::time::Duration::from_secs(10),
        "NFR-P-007 violated: {elapsed:?}"
    );
}
