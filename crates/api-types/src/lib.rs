//! Shared wire types for okaki's loopback HTTP surfaces (design §5.1, §5.2).
//!
//! The structured error envelope is common to inference and management APIs:
//! every failure carries a stable registry code plus remediation text
//! (design §5.1, RT-ADMGT-004).

use serde::{Deserialize, Serialize};

/// Structured error envelope returned by all okaki HTTP surfaces.
#[derive(Clone, Debug, Deserialize, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub struct ErrorEnvelope {
    /// Stable registry code, e.g. `OKK-SEC-0101` (design §5.1).
    pub code: String,
    /// Human-readable explanation of what happened.
    pub message: String,
    /// Concrete remediation steps for the operator (fail-closed UX, PM-03).
    #[serde(skip_serializing_if = "Option::is_none")]
    pub remediation: Option<String>,
    /// Knowledge-base identifier backing the remediation, e.g. `OKK-KB-0042`.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub remediation_kb: Option<String>,
    /// Correlation ID for log/audit lookup (OBS-006).
    #[serde(skip_serializing_if = "Option::is_none")]
    pub correlation_id: Option<String>,
}

impl ErrorEnvelope {
    pub fn new(code: impl Into<String>, message: impl Into<String>) -> Self {
        Self {
            code: code.into(),
            message: message.into(),
            remediation: None,
            remediation_kb: None,
            correlation_id: None,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn envelope_roundtrips_with_optionals_omitted() {
        let e = ErrorEnvelope::new("OKK-SVC-0102", "a second okakid instance is running");
        let json = serde_json::to_string(&e).unwrap();
        assert!(!json.contains("remediation"));
        let back: ErrorEnvelope = serde_json::from_str(&json).unwrap();
        assert_eq!(back, e);
    }
}
