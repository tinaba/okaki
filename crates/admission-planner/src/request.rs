//! Dry-run admission request: the fully-resolved inputs of one evaluation
//! (RT-ADM-002 immutable metadata, design §6.1 budget inputs, and the
//! current observed resource usage).
//!
//! The struct is the serde surface of both the HTTP endpoint
//! (`POST /admin/v1/admission/dry-run`) and the gRPC
//! `Admission.DryRun` request extension, so the two surfaces cannot drift.
//! Unknown fields are rejected (`deny_unknown_fields`): a misspelled input
//! fails closed instead of silently taking a default.

use crate::error::PlannerError;
use okaki_plan_digest::RUNTIME_PROFILES;
use serde::Deserialize;

/// Upper bound on `total_layers`. The automatic placement search is O(`g`),
/// so a request-driven bound keeps the per-evaluation worker work bounded
/// (defensive; real indexed manifests are far below this).
pub const MAX_TOTAL_LAYERS: i64 = 65_536;

/// One dry-run evaluation request. All fields are required unless marked
/// `Option`; validation via [`DryRunRequest::validate`] is fail-closed.
#[derive(Debug, Clone, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct DryRunRequest {
    /// Logical model identifier (informational; the digest uses the revision).
    pub model_id: String,
    /// Immutable resolved model revision (RT-MOD-001, RT-ADM-003).
    pub model_revision: String,
    /// One of the five documented profiles, exact case
    /// (design §6.1; [`RUNTIME_PROFILES`]).
    pub runtime_profile: String,
    /// Concurrent sequences (Appendix A.3 `slots`).
    pub slots: i64,
    /// Per-slot context limit (Appendix A.3 `context_limit_tokens`).
    pub context_limit_tokens: i64,
    /// Canonical KV-cache format identifier (RT-ADM-007).
    pub kv_format: String,
    /// Tokens per micro-batch (design §6.1 activation term).
    pub micro_batch: i64,
    /// Revision of the shipped capability matrix (design §6.3).
    pub capability_matrix_revision: String,

    // --- Indexed-manifest tensor summary (RT-ADM-002, PR-028 budget inputs)
    /// Total transformer layers in the indexed manifest.
    pub total_layers: i64,
    /// Weight bytes of one transformer layer.
    pub per_layer_weight_bytes: u64,
    /// Weight bytes outside the transformer layers (embeddings, head, ...).
    pub non_layer_weight_bytes: u64,
    /// KV-cache bytes per (slot, token) for `kv_format`.
    pub kv_bytes_per_slot_token: u64,
    /// Model hidden size.
    pub hidden_size: i64,
    /// Model vocabulary size.
    pub vocab_size: i64,

    // --- Hardware snapshot (docs/canonical-json.md §2; digest inputs)
    /// GPU compute capability as `major.minor` (e.g. `8.6`).
    pub compute_capability: String,
    /// NVML-reported driver version (RT-ADM-004 revalidation trigger).
    pub driver_version: String,
    /// Physical GPU UUID (exact device identity).
    pub gpu_uuid: String,
    /// Total VRAM in bytes.
    pub total_memory_bytes: u64,

    // --- Current observed resource usage (placement inputs, not digests)
    /// Host memory available to the engine right now.
    pub available_host_memory_bytes: u64,
    /// Memory committed by processes outside okaki (safety-reserve input).
    /// Required: an explicit observation, including a measured zero. An
    /// omitted observation must not be read as zero (RT-ADM-002, RT-MEM-004,
    /// fail-closed), so the field has no serde default.
    pub external_committed_bytes: u64,
    /// Memory currently used by the display. `None` means "not observed" and
    /// takes the documented default reserve ([`crate::budget::
    /// DISPLAY_RESERVE_DEFAULT_BYTES`]).
    #[serde(default)]
    pub display_used_bytes: Option<u64>,

    /// Explicit layer placement for the `MANUAL` profile (RT-MEM-007).
    /// Required (and validated against `total_layers`) exactly when
    /// `runtime_profile == "MANUAL"`; ignored otherwise.
    #[serde(default)]
    pub manual_gpu_layers: Option<i64>,
}

impl DryRunRequest {
    /// Fail-closed validation of every field. Returns the first violation;
    /// the caller maps [`PlannerError`] to the HTTP/gRPC error surface.
    pub fn validate(&self) -> Result<(), PlannerError> {
        for (field, value) in [
            ("model_id", &self.model_id),
            ("model_revision", &self.model_revision),
            ("kv_format", &self.kv_format),
            (
                "capability_matrix_revision",
                &self.capability_matrix_revision,
            ),
            ("compute_capability", &self.compute_capability),
            ("driver_version", &self.driver_version),
            ("gpu_uuid", &self.gpu_uuid),
        ] {
            if value.is_empty() {
                return Err(PlannerError::EmptyField { field });
            }
        }

        if !RUNTIME_PROFILES.contains(&self.runtime_profile.as_str()) {
            return Err(PlannerError::UnknownRuntimeProfile {
                value: self.runtime_profile.clone(),
            });
        }

        for (field, value) in [
            ("slots", self.slots),
            ("context_limit_tokens", self.context_limit_tokens),
            ("micro_batch", self.micro_batch),
            ("total_layers", self.total_layers),
            ("hidden_size", self.hidden_size),
            ("vocab_size", self.vocab_size),
        ] {
            if value < 1 {
                return Err(PlannerError::OutOfRange {
                    field,
                    value,
                    min: 1,
                    max: None,
                });
            }
        }
        if self.total_layers > MAX_TOTAL_LAYERS {
            return Err(PlannerError::OutOfRange {
                field: "total_layers",
                value: self.total_layers,
                min: 1,
                max: Some(MAX_TOTAL_LAYERS),
            });
        }
        for (field, value) in [
            ("per_layer_weight_bytes", self.per_layer_weight_bytes),
            ("kv_bytes_per_slot_token", self.kv_bytes_per_slot_token),
            ("total_memory_bytes", self.total_memory_bytes),
            (
                "available_host_memory_bytes",
                self.available_host_memory_bytes,
            ),
        ] {
            if value == 0 {
                return Err(PlannerError::OutOfRange {
                    field,
                    value: 0,
                    min: 1,
                    max: None,
                });
            }
        }

        if self.runtime_profile == "MANUAL" {
            match self.manual_gpu_layers {
                Some(layers) if (0..=self.total_layers).contains(&layers) => {}
                _ => {
                    return Err(PlannerError::ManualPlacementInvalid {
                        total_layers: self.total_layers,
                    })
                }
            }
        }

        Ok(())
    }
}
