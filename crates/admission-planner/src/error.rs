//! Fail-closed validation and computation errors for the dry-run planner.

use okaki_plan_digest::PlanDigestError;
use thiserror::Error;

/// Every way a dry-run evaluation can fail. All variants are validation or
/// computation failures: the planner never guesses or degrades (fail-closed,
/// design §6.2). None of them mutates any state.
#[derive(Debug, Error)]
#[non_exhaustive]
pub enum PlannerError {
    /// A required string field was empty.
    #[error("dry-run field `{field}` must be a non-empty string")]
    EmptyField { field: &'static str },

    /// A required integer field was outside its documented range.
    #[error("dry-run field `{field}` must be in {min}..={max:?}, got {value}")]
    OutOfRange {
        field: &'static str,
        value: i64,
        min: i64,
        max: Option<i64>,
    },

    /// `runtime_profile` was not one of the five documented profiles.
    #[error("runtime_profile `{value}` is not one of the documented runtime profiles")]
    UnknownRuntimeProfile { value: String },

    /// The `MANUAL` profile requires an explicit, in-range `manual_gpu_layers`
    /// (RT-MEM-007); a missing or out-of-range value is rejected, never
    /// defaulted.
    #[error("runtime_profile MANUAL requires manual_gpu_layers within 0..={total_layers}")]
    ManualPlacementInvalid { total_layers: i64 },

    /// A budget term exceeded the representable range. The request is
    /// rejected rather than evaluated with wrapping arithmetic.
    #[error("budget term `{term}` overflowed the representable range")]
    Overflow { term: &'static str },

    /// Canonical-JSON digest validation failed (docs/canonical-json.md §1,
    /// including the rule-6 integer-literal limit: such inputs are reported,
    /// never hashed).
    #[error(transparent)]
    Digest(#[from] PlanDigestError),
}
