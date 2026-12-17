//! Planner-level tests for PR-031: acceptance scenarios AC-003..AC-006,
//! RT-MEM-007 (MANUAL), digest reproducibility (RT-ADM-003), and the
//! NFR-P-007 latency bound on an indexed-manifest-sized request.

use okaki_admission_planner::{
    advisories_from_json, canonical_advisories_json, evaluate_plan, evaluate_plan_at,
    AdvisoryWarning, DryRunRequest, PlannerError, BACKEND_ROUTE_CPU, BACKEND_ROUTE_CUDA,
    BACKEND_ROUTE_NONE, EXECUTION_CLASS_CPU_RAM, EXECUTION_CLASS_FULL_GPU,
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
    assert_eq!(
        plan.limiting_resource.as_deref(),
        Some(LIMITING_RESOURCE_HOST_MEMORY)
    );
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
    assert_eq!(
        plan.limiting_resource.as_deref(),
        Some(LIMITING_RESOURCE_HOST_MEMORY)
    );
}

#[test]
fn remediation_reports_a_reduction_that_makes_a_gpu_placement_fit() {
    // The remedy is a GPU placement, not CPU-only: 4 slots x 65536 tokens
    // of KV (16 GiB) rules out every GPU placement and the CPU fallback,
    // but reducing slots to 1 lets the full-GPU placement fit again.
    let mut req = base_request();
    req.available_host_memory_bytes = GIB;
    req.slots = 4;
    req.context_limit_tokens = 65_536;
    let plan = evaluate_plan_at(&req, fixed_time()).unwrap();
    assert_eq!(plan.execution_class, EXECUTION_CLASS_NOT_RUNNABLE);
    assert_eq!(plan.warnings.len(), 1);
    assert_eq!(plan.warnings[0].suggestion_kind, "reduce_slots");
    assert_eq!(plan.warnings[0].field, "slots");
    assert!(
        plan.warnings[0]
            .expected_effect
            .starts_with("Full-GPU placement fits"),
        "effect names the resulting placement: {}",
        plan.warnings[0].expected_effect
    );
}

#[test]
fn cpu_plans_account_for_activation_peak() {
    // RT-MEM-003: with g == 0 the activations are host-resident and must
    // count against host memory, not vanish (vram_required is 0 for g == 0).
    let mut req = base_request();
    req.total_memory_bytes = 4 * GIB; // force CPU placement
    req.micro_batch = 1;
    req.available_host_memory_bytes = 11 * GIB;
    let plan = evaluate_plan_at(&req, fixed_time()).unwrap();
    assert_eq!(plan.execution_class, EXECUTION_CLASS_CPU_RAM);
    // weights 9 GiB + pinned 0.5 + runtime 0.25 + KV 512 MiB + activations
    // 2 * 1 * (4096 + 32000) * 4 = 288_768 B, within the 11 GiB budget.
    assert!(plan.estimated_peak_ram_bytes <= 11 * GIB);

    // Growing the micro-batch pushes the same plan over the host budget:
    // activations become 8192 * 288_768 B = 2.2 GiB, past 11 GiB total.
    let mut req = base_request();
    req.total_memory_bytes = 4 * GIB;
    req.micro_batch = 8192;
    req.available_host_memory_bytes = 11 * GIB;
    let plan = evaluate_plan_at(&req, fixed_time()).unwrap();
    assert_eq!(
        plan.execution_class, EXECUTION_CLASS_NOT_RUNNABLE,
        "CPU activation peak must count toward the host budget"
    );
    assert_eq!(
        plan.limiting_resource.as_deref(),
        Some(LIMITING_RESOURCE_HOST_MEMORY)
    );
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
    assert_eq!(
        plan.limiting_resource.as_deref(),
        Some(LIMITING_RESOURCE_GPU_MEMORY)
    );
    assert_eq!(plan.gpu_layers, 32);
    // No reduction helps while the placement is pinned: even the smallest
    // KV (1 slot, 1 token) still overshoots 2 GiB VRAM.
    assert!(plan.warnings.is_empty());
}

#[test]
fn manual_gpu_rejection_can_report_a_remediation() {
    // Pinned MANUAL layers stay pinned, but a KV reduction can still make
    // the pinned placement fit: kv 12 GiB -> 3 GiB fits 24 GiB VRAM.
    let mut req = base_request();
    req.runtime_profile = "MANUAL".to_string();
    req.manual_gpu_layers = Some(32);
    req.slots = 4;
    req.kv_bytes_per_slot_token = 768 * 1024; // 4 * 4096 * 768 KiB = 12 GiB
    let plan = evaluate_plan_at(&req, fixed_time()).unwrap();
    assert_eq!(plan.execution_class, EXECUTION_CLASS_NOT_RUNNABLE);
    assert_eq!(
        plan.limiting_resource.as_deref(),
        Some(LIMITING_RESOURCE_GPU_MEMORY)
    );
    assert_eq!(plan.warnings.len(), 1);
    assert_eq!(plan.warnings[0].suggestion_kind, "reduce_slots");
    assert!(
        plan.warnings[0]
            .expected_effect
            .starts_with("Full-GPU placement fits"),
        "effect names the resulting placement: {}",
        plan.warnings[0].expected_effect
    );
}

#[test]
fn manual_cpu_rejection_reports_host_memory() {
    // A rejected pinned CPU placement (g == 0) must still carry the
    // limiting resource instead of leaving it unset.
    let mut req = base_request();
    req.runtime_profile = "MANUAL".to_string();
    req.manual_gpu_layers = Some(0);
    req.available_host_memory_bytes = 64 * MIB; // weights alone don't fit
    let plan = evaluate_plan_at(&req, fixed_time()).unwrap();
    assert_eq!(plan.execution_class, EXECUTION_CLASS_NOT_RUNNABLE);
    assert_eq!(plan.gpu_layers, 0);
    assert_eq!(
        plan.limiting_resource.as_deref(),
        Some(LIMITING_RESOURCE_HOST_MEMORY)
    );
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
        "external_committed_bytes": 0,
        "typo_field": 7
    }"#;
    let parsed: Result<DryRunRequest, _> = serde_json::from_str(json);
    assert!(parsed.is_err(), "deny_unknown_fields must reject typos");
}

#[test]
fn usage_fields_require_explicit_measurement() {
    // external_committed_bytes has no serde default: an omitted observation
    // must not be read as free (RT-ADM-002, RT-MEM-004, fail-closed).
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
    let parsed: Result<DryRunRequest, _> = serde_json::from_str(json);
    assert!(
        parsed.is_err(),
        "omitted external_committed_bytes must fail closed"
    );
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
        "total_memory_bytes": 8589934592, "available_host_memory_bytes": 8589934592,
        "external_committed_bytes": 0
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

// --- PR-032: structured advisory persistence + identical rendering -----

/// The canonical rendering is pinned byte-for-byte: the CLI and the
/// management API both reproduce exactly this string for the same advisory
/// data (RT-ADM-008, PM-03). The golden file is shared with the okakid and
/// okakictl rendering tests.
const ADVISORY_GOLDEN: &str = include_str!("golden/advisories_canonical.json");

fn sample_advisories() -> Vec<AdvisoryWarning> {
    advisories_from_json(ADVISORY_GOLDEN).expect("golden fixture is valid")
}

#[test]
fn canonical_advisories_json_matches_golden() {
    let rendered = canonical_advisories_json(&sample_advisories());
    assert_eq!(rendered, ADVISORY_GOLDEN);
}

#[test]
fn advisory_round_trip_preserves_all_five_fields() {
    let advisory = AdvisoryWarning {
        suggestion_kind: "reduce_slots".to_string(),
        field: "slots".to_string(),
        target_value: "1".to_string(),
        expected_effect: "CPU-only placement fits after the reduction".to_string(),
        kb_id: "OKK-KB-0024".to_string(),
    };
    let rendered = canonical_advisories_json(std::slice::from_ref(&advisory));
    // Array form (canonical rendering itself) round-trips unchanged.
    assert_eq!(
        advisories_from_json(&rendered).unwrap(),
        vec![advisory.clone()]
    );
    // A.3 dry-run plan form (`warnings` key) and the plan-history detail
    // envelope form (`advisories` key) extract the same data.
    let plan_envelope = format!("{{\"plan_id\":\"p\",\"warnings\":{rendered}}}");
    assert_eq!(
        advisories_from_json(&plan_envelope).unwrap(),
        vec![advisory.clone()]
    );
    let history_envelope = format!("{{\"plan_id\":\"p\",\"advisories\":{rendered}}}");
    assert_eq!(
        advisories_from_json(&history_envelope).unwrap(),
        vec![advisory]
    );
}

#[test]
fn planner_warnings_survive_plan_json_persistence_round_trip() {
    // The persistence path stores the serialized A.3 plan JSON; extracting
    // the warnings from that JSON must yield the planner's advisories
    // unchanged (RT-ADM-008: full structured data, no prose loss).
    let mut req = base_request();
    req.available_host_memory_bytes = 64 * GIB;
    req.kv_bytes_per_slot_token = 8 * MIB;
    let plan = evaluate_plan_at(&req, fixed_time()).unwrap();
    assert_eq!(plan.execution_class, EXECUTION_CLASS_NOT_RUNNABLE);
    assert_eq!(plan.warnings.len(), 1);

    let plan_json = serde_json::to_string(&plan).unwrap();
    let restored = advisories_from_json(&plan_json).unwrap();
    assert_eq!(restored, plan.warnings);

    // The canonical rendering of the restored advisories equals the
    // rendering of the planner's own advisories.
    assert_eq!(
        canonical_advisories_json(&restored),
        canonical_advisories_json(&plan.warnings)
    );
}

#[test]
fn advisories_from_json_rejects_unsupported_shape() {
    let err = advisories_from_json("{\"plan_id\":\"p\"}").unwrap_err();
    assert!(err.to_string().contains("advisories"));
}
