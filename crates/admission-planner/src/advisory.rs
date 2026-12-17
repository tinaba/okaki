//! Structured advisory rendering (PR-032).
//!
//! RT-ADM-008 requires safe remediation suggestions to be *structured*
//! (`{suggestion_kind, field, target_value, expected_effect, kb_id}`) and
//! PM-03 requires them to render identically everywhere they surface. This
//! module is the single canonical renderer: the CLI (`okakictl`) and the
//! management API plan-history responses both go through it (directly or via
//! the same `serde_json` compact serialization of [`AdvisoryWarning`]), so
//! the same advisory data can never drift into different text.
//!
//! Rendering is deliberately *not* prose: advisories stay machine-readable
//! structured data end to end (golden-pinned in tests).

use crate::plan::AdvisoryWarning;
use serde::Deserialize;

/// Canonical rendering of advisories as compact JSON (field order follows
/// the `AdvisoryWarning` declaration: `suggestion_kind`, `field`,
/// `target_value`, `expected_effect`, `kb_id`).
///
/// This is the exact byte string shared by:
/// - the plan-history API `advisories` array (compact `serde_json`),
/// - `okakictl admission advisories` stdout.
pub fn canonical_advisories_json(advisories: &[AdvisoryWarning]) -> String {
    serde_json::to_string(advisories)
        .expect("advisory fields are plain strings; serialization cannot fail")
}

/// Extract advisories from persisted plan JSON or a rendered advisory array.
///
/// Accepted inputs (in order of preference):
/// 1. a top-level JSON array of advisories (the canonical rendering itself),
/// 2. an object with a `warnings` key (Appendix A.3 dry-run plan shape),
/// 3. an object with an `advisories` key (plan-history detail envelope).
pub fn advisories_from_json(json: &str) -> Result<Vec<AdvisoryWarning>, serde_json::Error> {
    #[derive(Deserialize)]
    struct Envelope {
        #[serde(default)]
        warnings: Option<Vec<AdvisoryWarning>>,
        #[serde(default)]
        advisories: Option<Vec<AdvisoryWarning>>,
    }

    let value: serde_json::Value = serde_json::from_str(json)?;
    if let Ok(list) = serde_json::from_value::<Vec<AdvisoryWarning>>(value) {
        return Ok(list);
    }
    let envelope: Envelope = serde_json::from_str(json)?;
    if let Some(list) = envelope.warnings {
        return Ok(list);
    }
    if let Some(list) = envelope.advisories {
        return Ok(list);
    }
    Err(serde::de::Error::custom(
        "input is not an advisory array and has no 'warnings' or 'advisories' key",
    ))
}
