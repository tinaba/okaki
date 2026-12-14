//! Fail-closed validation errors for digest inputs.

use thiserror::Error;

/// Validation errors for [`crate::PlanDigestInput`] and
/// [`crate::HardwareSnapshotInput`].
///
/// Invalid inputs are never hashed: every digest function validates first
/// and returns an error (docs/canonical-json.md §2–§3, fail-closed).
#[derive(Debug, Error)]
pub enum PlanDigestError {
    /// A required string field was empty.
    #[error("field `{field}` must be a non-empty string")]
    EmptyField { field: &'static str },

    /// `runtime_profile` was not one of the allowed profiles.
    #[error(
        "field `runtime_profile` must be one of EXACT, PERFORMANCE, CAPACITY, BEST_EFFORT, MANUAL; got `{value}`"
    )]
    UnknownRuntimeProfile { value: String },

    /// `hardware_snapshot_digest` was not 64 lowercase hex characters.
    #[error("field `hardware_snapshot_digest` must be 64 lowercase hex characters; got `{value}`")]
    InvalidHardwareSnapshotDigest { value: String },

    /// A positive-integer field was zero or negative.
    #[error("field `{field}` must be at least 1; got {value}")]
    NonPositiveInteger { field: &'static str, value: i64 },

    /// `total_memory_bytes` was zero.
    #[error("field `total_memory_bytes` must be at least 1; got {value}")]
    ZeroTotalMemory { value: u64 },
}
