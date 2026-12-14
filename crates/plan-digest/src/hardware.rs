//! Hardware snapshot digest (docs/canonical-json.md §2).

use crate::canonical::canonical_digest;
use crate::ensure_non_empty;
use crate::error::PlanDigestError;
use serde_json::{json, Value};

/// The planning-relevant, reproducible hardware facts behind
/// `hardware_snapshot_digest`.
///
/// Field selection is normative and closed: docs/canonical-json.md §2 lists
/// the four fields, the rationale for each, and the deliberately excluded
/// volatile fields (free memory, temperature, power, clocks, timestamps).
/// Every included field must be reproducible across runs on an unchanged
/// system so that RT-ADM-005 apply-time revalidation does not reject plans
/// on unchanged hardware.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct HardwareSnapshotInput {
    /// GPU compute capability as `major.minor` (e.g. `8.6`); kernel and
    /// capability selection is per architecture (design §6.1).
    pub compute_capability: String,
    /// NVML-reported driver version; a driver change is a revalidation
    /// trigger (RT-ADM-004).
    pub driver_version: String,
    /// Physical GPU UUID; exact device identity.
    pub gpu_uuid: String,
    /// Total VRAM in bytes; budget-model input (design §6.1).
    pub total_memory_bytes: u64,
}

impl HardwareSnapshotInput {
    /// The canonical JSON document: an object with exactly the four keys of
    /// docs/canonical-json.md §2.
    ///
    /// Fails closed with [`PlanDigestError`] when any field violates
    /// validation; an invalid snapshot is never hashed.
    pub fn canonical_document(&self) -> Result<Value, PlanDigestError> {
        ensure_non_empty("compute_capability", &self.compute_capability)?;
        ensure_non_empty("driver_version", &self.driver_version)?;
        ensure_non_empty("gpu_uuid", &self.gpu_uuid)?;
        if self.total_memory_bytes == 0 {
            return Err(PlanDigestError::ZeroTotalMemory {
                value: self.total_memory_bytes,
            });
        }
        Ok(json!({
            "compute_capability": self.compute_capability,
            "driver_version": self.driver_version,
            "gpu_uuid": self.gpu_uuid,
            "total_memory_bytes": self.total_memory_bytes,
        }))
    }

    /// SHA-256 hex digest (64 lowercase characters) of the canonical
    /// hardware snapshot document.
    pub fn hardware_snapshot_digest(&self) -> Result<String, PlanDigestError> {
        Ok(canonical_digest(&self.canonical_document()?))
    }
}

#[cfg(test)]
mod tests {
    use super::HardwareSnapshotInput;

    fn snapshot() -> HardwareSnapshotInput {
        HardwareSnapshotInput {
            compute_capability: "8.6".into(),
            driver_version: "560.94".into(),
            gpu_uuid: "GPU-2f14a5b1-c3d6-4a7e-9b02-1d8e5f6a7b3c".into(),
            total_memory_bytes: 25_769_803_776,
        }
    }

    #[test]
    fn digest_is_deterministic_and_rendered_as_lower_hex() {
        let first = snapshot().hardware_snapshot_digest().expect("valid");
        let second = snapshot().hardware_snapshot_digest().expect("valid");
        assert_eq!(first, second);
        assert_eq!(first.len(), 64);
        assert!(first
            .chars()
            .all(|c| c.is_ascii_digit() || ('a'..='f').contains(&c)));
    }

    #[test]
    fn canonical_document_has_exactly_the_four_spec_keys() {
        // Pins the field selection of docs/canonical-json.md §2: adding,
        // removing, or renaming a digest field must update the spec and
        // this test together.
        let document = snapshot().canonical_document().expect("valid");
        let mut keys: Vec<&String> = document.as_object().expect("object").keys().collect();
        keys.sort();
        assert_eq!(
            keys,
            vec![
                "compute_capability",
                "driver_version",
                "gpu_uuid",
                "total_memory_bytes",
            ]
        );
    }

    #[test]
    fn every_included_field_changes_the_digest() {
        let base = snapshot().hardware_snapshot_digest().expect("valid");
        let mutations = [
            HardwareSnapshotInput {
                compute_capability: "8.9".into(),
                ..snapshot()
            },
            HardwareSnapshotInput {
                driver_version: "561.09".into(),
                ..snapshot()
            },
            HardwareSnapshotInput {
                gpu_uuid: "GPU-00000000-0000-0000-0000-000000000000".into(),
                ..snapshot()
            },
            HardwareSnapshotInput {
                total_memory_bytes: 25_769_803_775,
                ..snapshot()
            },
        ];
        for mutated in mutations {
            assert_ne!(
                mutated.hardware_snapshot_digest().expect("valid"),
                base,
                "each included field must be digest-relevant"
            );
        }
    }

    #[test]
    fn invalid_fields_fail_closed() {
        assert!(matches!(
            HardwareSnapshotInput {
                compute_capability: String::new(),
                ..snapshot()
            }
            .hardware_snapshot_digest(),
            Err(crate::PlanDigestError::EmptyField {
                field: "compute_capability"
            })
        ));
        assert!(matches!(
            HardwareSnapshotInput {
                driver_version: String::new(),
                ..snapshot()
            }
            .hardware_snapshot_digest(),
            Err(crate::PlanDigestError::EmptyField {
                field: "driver_version"
            })
        ));
        assert!(matches!(
            HardwareSnapshotInput {
                gpu_uuid: String::new(),
                ..snapshot()
            }
            .hardware_snapshot_digest(),
            Err(crate::PlanDigestError::EmptyField { field: "gpu_uuid" })
        ));
        assert!(matches!(
            HardwareSnapshotInput {
                total_memory_bytes: 0,
                ..snapshot()
            }
            .hardware_snapshot_digest(),
            Err(crate::PlanDigestError::ZeroTotalMemory { value: 0 })
        ));
    }
}
