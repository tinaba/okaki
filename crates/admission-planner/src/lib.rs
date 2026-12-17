//! Dry-run admission planner (PR-031).
//!
//! Deterministic, side-effect-free admission planning for the control plane:
//! RT-ADM-001/002/003, NFR-P-007, acceptance scenarios AC-003..AC-006, over
//! the budget model of design §6.1, the plan-identity fields of §6.2, and
//! the capability-matrix revision of §6.3.
//!
//! # Public surface (consumed by the okakid admin API)
//!
//! - [`DryRunRequest`] — the fully-resolved evaluation inputs (serde surface
//!   of `POST /admin/v1/admission/dry-run` and the gRPC `Admission.DryRun`
//!   request extension).
//! - [`evaluate_plan`] / [`evaluate_plan_at`] — the pure planner: returns
//!   the Appendix A.3 [`AdmissionPlan`] or a fail-closed [`PlannerError`].
//! - [`canonical_advisories_json`] / [`advisories_from_json`] — the shared
//!   structured-advisory renderer (PR-032, RT-ADM-008, PM-03) used by the
//!   management API plan history and `okakictl`, so both render identically.
//!
//! The planner owns no state and mutates nothing: dry-run answers come from
//! the request plus the deterministic budget model, so a dry-run can never
//! change admission, registry, or engine state (design §6.2).
//!
//! # Digest reproducibility (RT-ADM-003)
//!
//! `plan_digest` and `hardware_snapshot_digest` come from `okaki-plan-digest`
//! (PR-030) over the canonical-JSON field lists of docs/canonical-json.md
//! §2–§3. Digest inputs contain no timestamps or volatile fields, so equal
//! inputs always produce byte-identical digests across runs. `plan_id` and
//! `created_at` are volatile and deliberately excluded from the digest.

mod advisory;
mod budget;
mod error;
mod plan;
mod request;
mod time;

pub use advisory::{advisories_from_json, canonical_advisories_json};
pub use error::PlannerError;
pub use plan::{
    evaluate_plan, evaluate_plan_at, AdmissionPlan, AdvisoryWarning, QualityChange,
    BACKEND_ROUTE_CPU, BACKEND_ROUTE_CUDA, BACKEND_ROUTE_NONE, EXECUTION_CLASS_CPU_RAM,
    EXECUTION_CLASS_FULL_GPU, EXECUTION_CLASS_GPU_RAM_HYBRID, EXECUTION_CLASS_NOT_RUNNABLE,
    LIMITING_RESOURCE_GPU_MEMORY, LIMITING_RESOURCE_HOST_MEMORY,
};
pub use request::DryRunRequest;
pub use time::rfc3339_utc;
