//! Canonical-JSON plan digest and hardware-snapshot digest (PR-030).
//!
//! Normative specification: [`docs/canonical-json.md`](../../../docs/canonical-json.md)
//! in the repository root. Implements RT-ADM-003 (immutable plan digest in
//! the admission result) and RT-ADM-005 (apply-time digest revalidation),
//! over the field list fixed by design §6.2.
//!
//! # Public surface (consumed by PR-031 dry-run admission)
//!
//! - [`PlanDigestInput`] / [`PlanDigestInput::plan_digest`] — the nine
//!   design §6.2 inputs and their SHA-256 hex digest.
//! - [`HardwareSnapshotInput`] /
//!   [`HardwareSnapshotInput::hardware_snapshot_digest`] — the four
//!   reproducible hardware fields and their digest.
//! - [`canonical_json`], [`canonical_json_from_str`], [`canonical_digest`] —
//!   the canonical encoder itself, for surfaces that must canonicalize
//!   arbitrary JSON (e.g. stored-plan revalidation).
//!
//! All digests are 64 lowercase hex characters. Validation is fail-closed:
//! invalid inputs are rejected with [`PlanDigestError`], never hashed.
//!
//! SHA-256 provider note: the engine-side first-party provider (design §16
//! OD-9) is not linkable from the control plane; this crate uses the same
//! SHA-256 algorithm via RustCrypto `sha2`, matching `okakid`'s audit hash
//! chain. See docs/canonical-json.md.

mod canonical;
mod error;
mod hardware;
mod plan;

pub use canonical::{canonical_digest, canonical_json, canonical_json_from_str};
pub use error::PlanDigestError;
pub use hardware::HardwareSnapshotInput;
pub use plan::{PlanDigestInput, RUNTIME_PROFILES};

pub(crate) fn ensure_non_empty(field: &'static str, value: &str) -> Result<(), PlanDigestError> {
    if value.is_empty() {
        Err(PlanDigestError::EmptyField { field })
    } else {
        Ok(())
    }
}

pub(crate) fn ensure_positive(field: &'static str, value: i64) -> Result<(), PlanDigestError> {
    if value >= 1 {
        Ok(())
    } else {
        Err(PlanDigestError::NonPositiveInteger { field, value })
    }
}
