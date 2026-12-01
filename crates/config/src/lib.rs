//! Strict configuration model for `okakid` (design §12).
//!
//! M0 establishes the schema shape and the fail-closed unknown-key rule:
//! deserialization rejects any key that is not part of the model. The full
//! loader (Windows `ProgramData` path, fail-coded startup abort) lands in M1
//! (PR-009).

use serde::Deserialize;

/// Top-level configuration model. Unknown keys are rejected at parse time
/// (design §12, SEC-002).
#[derive(Clone, Debug, Deserialize, PartialEq, Eq)]
#[serde(deny_unknown_fields)]
pub struct RootConfig {
    pub service: ServiceConfig,
}

#[derive(Clone, Debug, Deserialize, PartialEq, Eq)]
#[serde(deny_unknown_fields)]
pub struct ServiceConfig {
    /// Bind address. Must be loopback; enforcement is in the bind layer (PR-010).
    pub bind: String,
}

/// Parse configuration text with unknown-key rejection.
pub fn parse(input: &str) -> Result<RootConfig, String> {
    toml::from_str(input).map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn minimal_config_parses() {
        let c = parse("[service]\nbind = \"127.0.0.1:8443\"\n").unwrap();
        assert_eq!(c.service.bind, "127.0.0.1:8443");
    }

    #[test]
    fn unknown_key_is_rejected() {
        let err = parse("[service]\nbind = \"127.0.0.1:8443\"\nsecrets = []\n").unwrap_err();
        assert!(err.contains("unknown field"), "unexpected error: {err}");
    }
}
