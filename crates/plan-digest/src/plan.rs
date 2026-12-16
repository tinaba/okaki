//! Plan digest (docs/canonical-json.md §3; design §6.2).

use crate::canonical::canonical_digest;
use crate::error::PlanDigestError;
use crate::{ensure_non_empty, ensure_positive};
use serde_json::{json, Value};

/// Allowed runtime profiles (requirements Appendix A.3; proto
/// `RuntimeProfile`). The digest validates against this closed list so the
/// hashed value space stays well-defined (fail-closed).
pub const RUNTIME_PROFILES: [&str; 5] =
    ["EXACT", "PERFORMANCE", "CAPACITY", "BEST_EFFORT", "MANUAL"];

/// The nine digest inputs fixed by design §6.2 for `plan_digest`.
///
/// Field names, types, and validation are normative:
/// docs/canonical-json.md §3. The digest is computed only from these
/// fields — no timestamps, no volatile telemetry — so the same admission
/// request on unchanged hardware yields byte-identical digests across runs,
/// processes, and platforms (RT-ADM-003/005/007; M4 exit criteria).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PlanDigestInput {
    /// Immutable resolved model revision (RT-MOD-001).
    pub model_revision: String,
    /// One of [`RUNTIME_PROFILES`], exact case.
    pub runtime_profile: String,
    /// 64 lowercase hex characters: the [`crate::HardwareSnapshotInput`]
    /// digest the plan was computed for.
    pub hardware_snapshot_digest: String,
    /// Revision of the shipped capability matrix (design §6.3).
    pub capability_matrix_revision: String,
    /// Canonical KV-cache format identifier (RT-ADM-007); value space owned
    /// by the KV-cache policy, opaque to the digest.
    pub kv_format: String,
    /// Concurrent sequences (Appendix A.3 `slots`).
    pub slots: i64,
    /// Per-slot context limit (Appendix A.3 `context_limit_tokens`; the
    /// digest key follows design §6.2's `context_limit`).
    pub context_limit: i64,
    /// Tokens per micro-batch (design §6.1 budget terms).
    pub micro_batch: i64,
    /// Selected backend route (Appendix A.3 `backend`).
    pub backend_route: String,
}

impl PlanDigestInput {
    /// The canonical JSON document: an object with exactly the nine keys of
    /// design §6.2 / docs/canonical-json.md §3.
    ///
    /// Fails closed with [`PlanDigestError`] when any field violates
    /// validation; an invalid plan is never hashed.
    pub fn canonical_document(&self) -> Result<Value, PlanDigestError> {
        ensure_non_empty("model_revision", &self.model_revision)?;
        if !RUNTIME_PROFILES.contains(&self.runtime_profile.as_str()) {
            return Err(PlanDigestError::UnknownRuntimeProfile {
                value: self.runtime_profile.clone(),
            });
        }
        if !is_lower_hex64(&self.hardware_snapshot_digest) {
            return Err(PlanDigestError::InvalidHardwareSnapshotDigest {
                value: self.hardware_snapshot_digest.clone(),
            });
        }
        ensure_non_empty(
            "capability_matrix_revision",
            &self.capability_matrix_revision,
        )?;
        ensure_non_empty("kv_format", &self.kv_format)?;
        ensure_positive("slots", self.slots)?;
        ensure_positive("context_limit", self.context_limit)?;
        ensure_positive("micro_batch", self.micro_batch)?;
        ensure_non_empty("backend_route", &self.backend_route)?;
        Ok(json!({
            "model_revision": self.model_revision,
            "runtime_profile": self.runtime_profile,
            "hardware_snapshot_digest": self.hardware_snapshot_digest,
            "capability_matrix_revision": self.capability_matrix_revision,
            "kv_format": self.kv_format,
            "slots": self.slots,
            "context_limit": self.context_limit,
            "micro_batch": self.micro_batch,
            "backend_route": self.backend_route,
        }))
    }

    /// SHA-256 hex digest (64 lowercase characters) of the canonical plan
    /// document — the immutable `plan_digest` of RT-ADM-003.
    pub fn plan_digest(&self) -> Result<String, PlanDigestError> {
        Ok(canonical_digest(&self.canonical_document()?))
    }
}

fn is_lower_hex64(value: &str) -> bool {
    value.len() == 64
        && value
            .bytes()
            .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

#[cfg(test)]
mod tests {
    use super::{PlanDigestInput, RUNTIME_PROFILES};
    use crate::PlanDigestError;

    const HW_DIGEST: &str = "3f7ab9c1d2e4b6a8f0e2c4a6b8d0f2e4c6a8b0d2f4e6a8c0b2d4f6e8a1c3b5d7";

    fn input() -> PlanDigestInput {
        PlanDigestInput {
            model_revision: "hf:okaki/test-model-8b@gguf-9f2c1ab".into(),
            runtime_profile: "EXACT".into(),
            hardware_snapshot_digest: HW_DIGEST.into(),
            capability_matrix_revision: "0.1.0".into(),
            kv_format: "f16".into(),
            slots: 4,
            context_limit: 4096,
            micro_batch: 1,
            backend_route: "cuda-cublaslt".into(),
        }
    }

    #[test]
    fn canonical_document_has_exactly_the_nine_design_keys() {
        // Pins the design §6.2 field list: any change must update the spec,
        // design reference, and this test together.
        let document = input().canonical_document().expect("valid");
        let mut keys: Vec<&String> = document.as_object().expect("object").keys().collect();
        keys.sort();
        assert_eq!(
            keys,
            vec![
                "backend_route",
                "capability_matrix_revision",
                "context_limit",
                "hardware_snapshot_digest",
                "kv_format",
                "micro_batch",
                "model_revision",
                "runtime_profile",
                "slots",
            ]
        );
    }

    #[test]
    fn every_allowed_runtime_profile_is_accepted() {
        for profile in RUNTIME_PROFILES {
            let mut candidate = input();
            candidate.runtime_profile = (*profile).into();
            assert!(
                candidate.plan_digest().is_ok(),
                "profile {profile} must validate"
            );
        }
    }

    #[test]
    fn every_field_change_changes_the_digest() {
        // RT-ADM-007: slot, context, KV-format, and backend-route changes
        // invalidate plans; the digest must react to all nine inputs.
        let base = input().plan_digest().expect("valid");
        let mutations = [
            PlanDigestInput {
                model_revision: "hf:okaki/test-model-8b@gguf-000000".into(),
                ..input()
            },
            PlanDigestInput {
                runtime_profile: "BEST_EFFORT".into(),
                ..input()
            },
            PlanDigestInput {
                hardware_snapshot_digest:
                    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef".into(),
                ..input()
            },
            PlanDigestInput {
                capability_matrix_revision: "0.2.0".into(),
                ..input()
            },
            PlanDigestInput {
                kv_format: "q8_0".into(),
                ..input()
            },
            PlanDigestInput {
                slots: 5,
                ..input()
            },
            PlanDigestInput {
                context_limit: 8192,
                ..input()
            },
            PlanDigestInput {
                micro_batch: 2,
                ..input()
            },
            PlanDigestInput {
                backend_route: "cuda-vllm".into(),
                ..input()
            },
        ];
        for mutated in mutations {
            assert_ne!(
                mutated.plan_digest().expect("valid"),
                base,
                "every design §6.2 input must be digest-relevant"
            );
        }
    }

    #[test]
    fn invalid_fields_fail_closed() {
        // Empty string fields.
        for field in [
            "model_revision",
            "capability_matrix_revision",
            "kv_format",
            "backend_route",
        ] {
            let mut candidate = input();
            match field {
                "model_revision" => candidate.model_revision = String::new(),
                "capability_matrix_revision" => {
                    candidate.capability_matrix_revision = String::new();
                }
                "kv_format" => candidate.kv_format = String::new(),
                _ => candidate.backend_route = String::new(),
            }
            assert!(
                matches!(
                    candidate.plan_digest(),
                    Err(PlanDigestError::EmptyField { .. })
                ),
                "empty {field} must fail closed"
            );
        }

        // Runtime profile allowlist (exact case).
        for profile in ["exact", "Exact", "TURBO", ""] {
            let mut candidate = input();
            candidate.runtime_profile = profile.into();
            assert!(
                matches!(
                    candidate.plan_digest(),
                    Err(PlanDigestError::UnknownRuntimeProfile { .. })
                ),
                "profile {profile:?} must fail closed"
            );
        }

        // Hardware digest rendering: 64 lowercase hex characters only.
        let truncated = HW_DIGEST[..63].to_string();
        for digest in [
            HW_DIGEST.to_ascii_uppercase(),
            truncated,
            format!("{HW_DIGEST}g"),
            String::new(),
        ] {
            let mut candidate = input();
            candidate.hardware_snapshot_digest = digest.clone();
            assert!(
                matches!(
                    candidate.plan_digest(),
                    Err(PlanDigestError::InvalidHardwareSnapshotDigest { .. })
                ),
                "digest {digest:?} must fail closed"
            );
        }

        // Positive integers.
        for (field, value) in [("slots", 0i64), ("context_limit", -1), ("micro_batch", 0)] {
            let mut candidate = input();
            match field {
                "slots" => candidate.slots = value,
                "context_limit" => candidate.context_limit = value,
                _ => candidate.micro_batch = value,
            }
            assert!(
                matches!(
                    candidate.plan_digest(),
                    Err(PlanDigestError::NonPositiveInteger { .. })
                ),
                "{field}={value} must fail closed"
            );
        }
    }
}
