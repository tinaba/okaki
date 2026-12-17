//! Dry-run admission plan evaluation (PR-031).
//!
//! [`evaluate_plan`] is a pure function: it reads the request, evaluates the
//! design §6.1 budget model, classifies placement (AC-003..AC-006), assembles
//! the Appendix A.3 result, and returns it. It never touches the engine, the
//! registry, the audit log, or any other state — dry-run is side-effect free
//! by construction (RT-ADM-001).
//!
//! The `plan_digest` and `hardware_snapshot_digest` are computed by
//! `okaki-plan-digest` (PR-030) over the design §6.2 / docs/canonical-json.md
//! §3 field lists, which contain no timestamps or volatile fields: the same
//! inputs always produce byte-identical digests (RT-ADM-003).

use crate::budget;
use crate::error::PlannerError;
use crate::request::DryRunRequest;
use crate::time::rfc3339_utc;
use okaki_plan_digest::{HardwareSnapshotInput, PlanDigestInput};
use serde::{Deserialize, Serialize};
use std::time::SystemTime;

/// Appendix A.3 `execution_class` values.
pub const EXECUTION_CLASS_FULL_GPU: &str = "FULL_GPU";
pub const EXECUTION_CLASS_GPU_RAM_HYBRID: &str = "GPU_RAM_HYBRID";
pub const EXECUTION_CLASS_CPU_RAM: &str = "CPU_RAM";
pub const EXECUTION_CLASS_NOT_RUNNABLE: &str = "NOT_RUNNABLE";

/// Appendix A.3 `backend` route identifiers.
pub const BACKEND_ROUTE_CUDA: &str = "cuda-cublaslt";
pub const BACKEND_ROUTE_CPU: &str = "cpu-avx2";
/// Route placeholder for a `NOT_RUNNABLE` plan: nothing is selected, but the
/// plan digest still needs a canonical non-empty route value.
pub const BACKEND_ROUTE_NONE: &str = "none";

/// Appendix A.3 `limiting_resource` values.
pub const LIMITING_RESOURCE_GPU_MEMORY: &str = "gpu_memory";
pub const LIMITING_RESOURCE_HOST_MEMORY: &str = "host_memory";

/// A quality impact of the plan (Appendix A.3 `quality_changes`, proto
/// `QualityChange`). Dry-run does not yet emit quality changes: the runtime
/// profile quality allowlists arrive with the quality-policy work, so this
/// list is always empty in PR-031.
#[derive(Debug, Serialize, Deserialize)]
pub struct QualityChange {
    pub kind: String,
    pub field: String,
    pub from_value: String,
    pub to_value: String,
    pub rationale: String,
}

/// A structured remediation suggestion (Appendix A.3 `warnings`, proto
/// `Advisory`). `kb_id` stays empty until the advisory knowledge base is
/// populated; the structured shape is fixed now so PR-032 can render it.
///
/// `Clone`/`PartialEq`/`Deserialize` (PR-032) support plan-history
/// persistence: advisories are stored per field and re-rendered through
/// [`canonical_advisories_json`](crate::canonical_advisories_json), the same
/// renderer used by the CLI and the management API.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct AdvisoryWarning {
    pub suggestion_kind: String,
    pub field: String,
    pub target_value: String,
    pub expected_effect: String,
    pub kb_id: String,
}

/// The dry-run admission plan: exactly the Appendix A.3 keys, in A.3 order.
/// `Deserialize` supports reading persisted plans back (plan history, PR-032)
/// without a generic `serde_json::Value` that would re-sort keys.
#[derive(Debug, Serialize, Deserialize)]
pub struct AdmissionPlan {
    pub plan_id: String,
    pub plan_digest: String,
    pub model_revision: String,
    pub runtime_profile: String,
    pub execution_class: String,
    pub backend: String,
    pub hardware_snapshot_digest: String,
    pub capability_matrix_revision: String,
    pub gpu_layers: u64,
    pub cpu_layers: u64,
    pub estimated_peak_vram_bytes: u64,
    pub estimated_peak_ram_bytes: u64,
    pub kv_cache_bytes: u64,
    pub workspace_bytes: u64,
    pub slots: i64,
    pub context_limit_tokens: i64,
    pub quality_changes: Vec<QualityChange>,
    pub warnings: Vec<AdvisoryWarning>,
    pub limiting_resource: Option<String>,
    pub created_at: String,
}

/// Evaluate a dry-run request with the current time as `created_at`.
pub fn evaluate_plan(req: &DryRunRequest) -> Result<AdmissionPlan, PlannerError> {
    evaluate_plan_at(req, SystemTime::now())
}

/// Evaluate a dry-run request with an explicit `created_at` timestamp
/// (deterministic entry point for tests and future replay tooling).
pub fn evaluate_plan_at(
    req: &DryRunRequest,
    created_at: SystemTime,
) -> Result<AdmissionPlan, PlannerError> {
    req.validate()?;

    let total_layers = u64::try_from(req.total_layers).map_err(|_| PlannerError::Overflow {
        term: "total_layers",
    })?;
    let kv_cache_bytes = budget::kv_cache_bytes(req)?;

    // Placement selection via the shared selector (AC-003..AC-006,
    // RT-MEM-007). `limiting` names the resource that ruled placement out
    // when nothing fits.
    let selected = select_placement(req, total_layers)?;
    let mut limiting: Option<&'static str> = None;
    let mut manual_gpu_report: Option<u64> = None;
    if selected.is_none() {
        let pinned = req.runtime_profile == "MANUAL";
        let g = pinned_manual_layers(req);
        if pinned && g > 0 {
            // A rejected pinned GPU placement reports which budget failed;
            // a rejected CPU placement (g == 0 or automatic fallback) is
            // host-memory limited.
            limiting = Some(
                if budget::vram_required_bytes(req, g)? > req.total_memory_bytes {
                    LIMITING_RESOURCE_GPU_MEMORY
                } else {
                    LIMITING_RESOURCE_HOST_MEMORY
                },
            );
            manual_gpu_report = Some(g);
        } else {
            limiting = Some(LIMITING_RESOURCE_HOST_MEMORY);
        }
    }

    // Digests first: an invalid digest input fails closed before any plan is
    // assembled (RT-ADM-003; the rule-6 integer limit is reported, not
    // hashed).
    let hardware_snapshot_digest = HardwareSnapshotInput {
        compute_capability: req.compute_capability.clone(),
        driver_version: req.driver_version.clone(),
        gpu_uuid: req.gpu_uuid.clone(),
        total_memory_bytes: req.total_memory_bytes,
    }
    .hardware_snapshot_digest()?;

    let gpu_layers: u64;
    let cpu_layers: u64;
    let execution_class: &'static str;
    let backend: &'static str;
    let estimated_peak_vram_bytes: u64;
    let estimated_peak_ram_bytes: u64;
    let workspace_bytes: u64;
    let warnings: Vec<AdvisoryWarning>;

    match selected {
        Some(g) => {
            gpu_layers = g;
            cpu_layers = total_layers - g;
            estimated_peak_vram_bytes = budget::vram_required_bytes(req, g)?;
            estimated_peak_ram_bytes = budget::ram_required_bytes(req, g)?;
            workspace_bytes = if g == 0 {
                0
            } else {
                budget::BACKEND_WORKSPACE_BYTES
            };
            limiting = None;
            warnings = Vec::new();
            if g == 0 {
                execution_class = EXECUTION_CLASS_CPU_RAM;
                backend = BACKEND_ROUTE_CPU;
            } else if g == total_layers {
                execution_class = EXECUTION_CLASS_FULL_GPU;
                backend = BACKEND_ROUTE_CUDA;
            } else {
                execution_class = EXECUTION_CLASS_GPU_RAM_HYBRID;
                backend = BACKEND_ROUTE_CUDA;
            }
        }
        None => {
            // NOT_RUNNABLE: no placement fits. A rejected `MANUAL` GPU
            // placement reports its own budget terms; every other case
            // reports the CPU-shaped budget (the constraint that failed).
            gpu_layers = manual_gpu_report.unwrap_or(0);
            cpu_layers = total_layers - gpu_layers;
            estimated_peak_vram_bytes = budget::vram_required_bytes(req, gpu_layers)?;
            estimated_peak_ram_bytes = budget::ram_required_bytes(req, gpu_layers)?;
            workspace_bytes = if gpu_layers == 0 {
                0
            } else {
                budget::BACKEND_WORKSPACE_BYTES
            };
            execution_class = EXECUTION_CLASS_NOT_RUNNABLE;
            backend = BACKEND_ROUTE_NONE;
            // Remediation runs for every rejected placement, including a
            // rejected pinned MANUAL GPU layer count.
            warnings = remediation_warnings(req, total_layers)?;
        }
    }

    let plan_digest = PlanDigestInput {
        model_revision: req.model_revision.clone(),
        runtime_profile: req.runtime_profile.clone(),
        hardware_snapshot_digest: hardware_snapshot_digest.clone(),
        capability_matrix_revision: req.capability_matrix_revision.clone(),
        kv_format: req.kv_format.clone(),
        slots: req.slots,
        context_limit: req.context_limit_tokens,
        micro_batch: req.micro_batch,
        backend_route: backend.to_string(),
    }
    .plan_digest()?;

    let created = rfc3339_utc(created_at);

    Ok(AdmissionPlan {
        plan_id: uuid::Uuid::new_v4().to_string(),
        plan_digest,
        model_revision: req.model_revision.clone(),
        runtime_profile: req.runtime_profile.clone(),
        execution_class: execution_class.to_string(),
        backend: backend.to_string(),
        hardware_snapshot_digest,
        capability_matrix_revision: req.capability_matrix_revision.clone(),
        gpu_layers,
        cpu_layers,
        estimated_peak_vram_bytes,
        estimated_peak_ram_bytes,
        kv_cache_bytes,
        workspace_bytes,
        slots: req.slots,
        context_limit_tokens: req.context_limit_tokens,
        quality_changes: Vec::new(),
        warnings,
        limiting_resource: limiting.map(String::from),
        created_at: created,
    })
}

/// The largest feasible GPU layer count for the request, or the CPU-only
/// fallback `Some(0)` when the request fits on host memory.
///
/// `MANUAL` pins `g` to `manual_gpu_layers` (the budget rules still apply,
/// RT-MEM-007); the automatic profile searches downward from all-GPU and
/// falls back to CPU placement. Returns `Ok(None)` when no placement fits.
pub(crate) fn select_placement(
    req: &DryRunRequest,
    total_layers: u64,
) -> Result<Option<u64>, PlannerError> {
    if req.runtime_profile == "MANUAL" {
        let g = pinned_manual_layers(req);
        return Ok(budget::gpu_placement_fits(req, g)?.then_some(g));
    }
    for g in (1..=total_layers).rev() {
        if budget::gpu_placement_fits(req, g)? {
            return Ok(Some(g));
        }
    }
    Ok(budget::cpu_placement_fits(req)?.then_some(0))
}

fn pinned_manual_layers(req: &DryRunRequest) -> u64 {
    u64::try_from(req.manual_gpu_layers.unwrap_or(0)).unwrap_or(u64::MAX)
}

/// AC-006 remediation: when no placement fits, check in closed form whether
/// reducing `slots` to 1 or the context limit to 1 would make the request
/// runnable — under any automatic placement, or under the pinned `MANUAL`
/// layer count — and report the first such reduction as a structured
/// warning. When neither reduction helps, there is no safe remediation and
/// the warning list stays empty.
fn remediation_warnings(
    req: &DryRunRequest,
    total_layers: u64,
) -> Result<Vec<AdvisoryWarning>, PlannerError> {
    for (field, kind, current) in [
        ("slots", "reduce_slots", req.slots),
        (
            "context_limit_tokens",
            "reduce_context",
            req.context_limit_tokens,
        ),
    ] {
        if current <= 1 {
            continue;
        }
        let mut reduced = req.clone();
        if field == "slots" {
            reduced.slots = 1;
        } else {
            reduced.context_limit_tokens = 1;
        }
        if let Some(g) = select_placement(&reduced, total_layers)? {
            let placement = if g == 0 {
                "CPU-only placement"
            } else if g == total_layers {
                "Full-GPU placement"
            } else {
                "GPU/RAM hybrid placement"
            };
            return Ok(vec![AdvisoryWarning {
                suggestion_kind: kind.to_string(),
                field: field.to_string(),
                target_value: "1".to_string(),
                expected_effect: format!(
                    "{placement} fits after the reduction (KV cache shrinks from {} to {} bytes)",
                    budget::kv_cache_bytes(req)?,
                    budget::kv_cache_bytes(&reduced)?
                ),
                kb_id: String::new(),
            }]);
        }
    }
    Ok(Vec::new())
}
