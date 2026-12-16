//! Fail-closed validation errors for digest inputs.

use thiserror::Error;

/// Validation errors for [`crate::PlanDigestInput`],
/// [`crate::HardwareSnapshotInput`], and the generic canonical encoder
/// [`crate::canonical_json_from_str`].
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

    /// An integer literal outside the native `i64`/`u64` range whose digits
    /// are not the fixed point of the canonical `f64` rendering.
    ///
    /// Such a literal would be silently rounded to the same `f64` as a
    /// different integer (for example `18446744073709551617` rounds to the
    /// same value as `18446744073709551616`); canonicalization rejects it
    /// instead of letting distinct integers share a digest
    /// (docs/canonical-json.md §1 rule 6, fail-closed).
    #[error(
        "integer literal `{value}` is outside the i64/u64 range and is not preserved exactly by \
         the canonical number model; it is rejected instead of being silently rounded"
    )]
    IntegerLiteralNotExact { value: String },

    /// The input text is not valid JSON, or contains a number the parser
    /// rejects (overflow to non-finite, lone surrogate escape, ...).
    #[error("invalid JSON text: {source}")]
    InvalidJsonText {
        #[from]
        source: serde_json::Error,
    },
}
