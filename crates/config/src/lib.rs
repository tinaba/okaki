//! Strict configuration model for `okakid` (design §12).
//!
//! The control-plane shell loads a service config from the platform default
//! location and rejects non-loopback binds before the daemon opens any listener.

use serde::Deserialize;
use std::fs;
use std::net::SocketAddr;
use std::path::PathBuf;
use std::str::FromStr;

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

impl RootConfig {
    pub fn default_bind() -> &'static str {
        "127.0.0.1:8443"
    }
}

impl Default for RootConfig {
    fn default() -> Self {
        Self {
            service: ServiceConfig {
                bind: Self::default_bind().to_owned(),
            },
        }
    }
}

/// Parse configuration text with unknown-key rejection.
pub fn parse(input: &str) -> Result<RootConfig, String> {
    toml::from_str(input).map_err(|e| e.to_string())
}

/// Resolve the platform default config path.
pub fn default_config_path() -> PathBuf {
    if cfg!(windows) {
        let program_data = std::env::var("ProgramData")
            .or_else(|_| std::env::var("PROGRAMDATA"))
            .unwrap_or_else(|_| "C:/ProgramData".to_string());
        PathBuf::from(program_data)
            .join("Okaki")
            .join("config.toml")
    } else {
        std::env::var("HOME")
            .map(PathBuf::from)
            .unwrap_or_else(|_| PathBuf::from("."))
            .join(".config")
            .join("okaki")
            .join("config.toml")
    }
}

/// Create the default configuration file when it is missing.
pub fn ensure_default_config() -> Result<PathBuf, String> {
    let path = default_config_path();
    if path.exists() {
        return Ok(path);
    }

    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).map_err(|e| format!("failed to create config dir: {e}"))?;
    }

    let content = format!("[service]\nbind = \"{}\"\n", RootConfig::default_bind());
    fs::write(&path, content).map_err(|e| format!("failed to write default config: {e}"))?;
    Ok(path)
}

/// Load the default service config, creating a safe default if it is absent.
pub fn load_default() -> Result<RootConfig, String> {
    let path = ensure_default_config()?;
    let text =
        fs::read_to_string(&path).map_err(|e| format!("failed to read {}: {e}", path.display()))?;
    parse(&text)
}

/// Validate a bind literal and enforce loopback-only startup.
pub fn validate_bind(bind: &str) -> Result<(), String> {
    let addr =
        SocketAddr::from_str(bind).map_err(|e| format!("invalid bind address '{bind}': {e}"))?;
    let ip = addr.ip();
    if !ip.is_loopback() {
        return Err(format!(
            "non-loopback bind '{bind}' is rejected; use a loopback listener only"
        ));
    }
    Ok(())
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

    #[test]
    fn loopback_bind_is_accepted() {
        validate_bind("127.0.0.1:8443").unwrap();
    }

    #[test]
    fn non_loopback_bind_is_rejected() {
        let err = validate_bind("0.0.0.0:8443").unwrap_err();
        assert!(err.contains("non-loopback bind"));
    }
}
