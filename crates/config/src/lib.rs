//! Strict configuration model for `okakid` (design §12).
//!
//! The control-plane shell loads a service config from the platform default
//! location and rejects non-loopback binds before the daemon opens any listener.

pub mod presets;

use serde::Deserialize;
use std::fs;
use std::net::SocketAddr;
use std::path::{Path, PathBuf};
use std::str::FromStr;

/// Top-level configuration model. Unknown keys are rejected at parse time
/// (design §12, SEC-002).
#[derive(Clone, Debug, Deserialize, PartialEq, Eq)]
#[serde(deny_unknown_fields)]
pub struct RootConfig {
    pub service: ServiceConfig,
    #[serde(default)]
    pub engine: EngineConfig,
}

#[derive(Clone, Debug, Deserialize, PartialEq, Eq)]
#[serde(deny_unknown_fields)]
pub struct ServiceConfig {
    /// Bind address. Must be loopback; enforcement is in the bind layer (PR-010).
    pub bind: String,
}

/// Engine supervisor knobs (PR-021/022). All optional; the supervisor crate
/// supplies the defaults. The engine binary is never searched outside the
/// configured path.
#[derive(Clone, Debug, Default, Deserialize, PartialEq, Eq)]
#[serde(deny_unknown_fields)]
pub struct EngineConfig {
    /// Path to `okaki-engine` (or a test double).
    pub binary_path: Option<String>,
    /// Compatibility matrix handed to the engine over stdin bootstrap.
    pub matrix_path: Option<String>,
    /// Rolling restart window in seconds (design §10.2).
    pub restart_window_secs: Option<u64>,
    /// Maximum restarts allowed inside the window before quarantine.
    pub restart_budget: Option<u32>,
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
            engine: EngineConfig::default(),
        }
    }
}

/// Parse configuration text with unknown-key rejection.
///
/// Credential-pattern key names are refused first with `OKK-CRED-CONFIG-KEY`
/// (design §8 step 2, review PM-01, SEC-005): a token pasted into the config
/// file is rejected as a credential violation, not merely an unknown field,
/// and the refusal never echoes the value.
pub fn parse(input: &str) -> Result<RootConfig, String> {
    credentials::reject_credential_keys(input).map_err(|e| e.to_string())?;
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

#[derive(Clone, Debug, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "snake_case")]
pub enum CompatibilityStatus {
    Certified,
    Candidate,
    Uncertified,
}

impl CompatibilityStatus {
    pub fn as_str(&self) -> &'static str {
        match self {
            Self::Certified => "certified",
            Self::Candidate => "candidate",
            Self::Uncertified => "uncertified",
        }
    }

    pub fn allows_runtime(&self) -> bool {
        matches!(self, Self::Certified)
    }
}

#[derive(Clone, Debug, Deserialize, PartialEq, Eq)]
pub struct CompatibilityEntry {
    pub id: String,
    pub status: CompatibilityStatus,
    pub gpu_model: String,
    pub compute_capability: String,
    pub gpu_memory_gb: Option<u32>,
    pub operating_system: String,
    pub driver_min: String,
    pub driver_max: String,
    pub cuda_runtime: String,
    pub cublaslt: String,
    pub nvml: String,
    pub engine_version_min: String,
    pub engine_version_max: String,
    pub certification_run: String,
    pub notes: Option<String>,
}

#[derive(Clone, Debug, Deserialize, PartialEq, Eq)]
pub struct CompatibilityMatrix {
    #[serde(rename = "schema_version")]
    pub schema_version: String,
    pub entries: Vec<CompatibilityEntry>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DetectedRuntime {
    pub gpu_model: String,
    pub compute_capability: String,
    pub driver_version: String,
    pub cuda_runtime_version: String,
    pub cublaslt_version: String,
    pub nvml_version: String,
}

fn is_pending_value(value: &str) -> bool {
    let trimmed = value.trim();
    let lowered = trimmed.to_ascii_lowercase();
    lowered.starts_with("pending") || lowered.starts_with("todo")
}

pub fn parse_compatibility_matrix(input: &str) -> Result<CompatibilityMatrix, String> {
    serde_yaml::from_str(input).map_err(|e| e.to_string())
}

pub fn load_compatibility_matrix(path: impl AsRef<Path>) -> Result<CompatibilityMatrix, String> {
    let path = path.as_ref();
    let text = fs::read_to_string(path).map_err(|e| {
        format!(
            "failed to read compatibility matrix '{}': {e}",
            path.display()
        )
    })?;
    parse_compatibility_matrix(&text)
}

pub fn evaluate_runtime_compatibility(
    matrix: &CompatibilityMatrix,
    detected: &DetectedRuntime,
) -> Result<(), String> {
    let entry = matrix
        .entries
        .iter()
        .find(|entry| {
            entry.gpu_model == detected.gpu_model
                && entry.compute_capability == detected.compute_capability
        })
        .ok_or_else(|| {
            format!(
                "compatibility fail-closed: no matrix entry for GPU '{}' with compute capability '{}'",
                detected.gpu_model, detected.compute_capability
            )
        })?;

    if !entry.status.allows_runtime() {
        return Err(format!(
            "compatibility fail-closed: matrix entry '{}' is '{}' and therefore not certified for runtime startup",
            entry.id,
            entry.status.as_str()
        ));
    }

    let pending = [
        entry.driver_min.as_str(),
        entry.driver_max.as_str(),
        entry.cuda_runtime.as_str(),
        entry.cublaslt.as_str(),
        entry.nvml.as_str(),
        entry.engine_version_min.as_str(),
        entry.engine_version_max.as_str(),
        entry.certification_run.as_str(),
    ]
    .iter()
    .any(|value| is_pending_value(value));

    if pending {
        return Err(format!(
            "compatibility fail-closed: matrix entry '{}' still contains pending certification values",
            entry.id,
        ));
    }

    let detected_values = [
        detected.driver_version.as_str(),
        detected.cuda_runtime_version.as_str(),
        detected.cublaslt_version.as_str(),
        detected.nvml_version.as_str(),
    ];
    if detected_values.iter().any(|value| is_pending_value(value)) {
        return Err(format!(
            "compatibility fail-closed: detected runtime values for '{}' are still pending certification",
            entry.id,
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
    fn engine_section_parses() {
        let c = parse(
            "[service]\nbind = \"127.0.0.1:8443\"\n\n[engine]\nbinary_path = \"/opt/okaki/okaki-engine\"\nrestart_budget = 5\n",
        )
        .unwrap();
        assert_eq!(
            c.engine.binary_path.as_deref(),
            Some("/opt/okaki/okaki-engine")
        );
        assert_eq!(c.engine.restart_budget, Some(5));
        assert_eq!(c.engine.matrix_path, None);
    }

    #[test]
    fn engine_section_is_optional() {
        let c = parse("[service]\nbind = \"127.0.0.1:8443\"\n").unwrap();
        assert_eq!(c.engine, EngineConfig::default());
    }

    #[test]
    fn unknown_engine_key_is_rejected() {
        let err =
            parse("[service]\nbind = \"127.0.0.1:8443\"\n\n[engine]\nwarmed = true\n").unwrap_err();
        assert!(err.contains("unknown field"), "unexpected error: {err}");
    }

    #[test]
    fn credential_key_in_config_is_rejected_without_echo() {
        let err = parse(
            "[service]\nbind = \"127.0.0.1:8443\"\n\n[acquisition]\nhf_token = \"hf_pasted_secret\"\n",
        )
        .unwrap_err();
        assert!(
            err.contains("OKK-CRED-CONFIG-KEY"),
            "unexpected error: {err}"
        );
        assert!(
            !err.contains("hf_pasted_secret"),
            "refusal must never echo the value: {err}"
        );
    }

    #[test]
    fn credential_key_in_table_array_is_rejected_without_echo() {
        // A token pasted inside a TOML array of tables must reach the
        // credential scan (not fall through to the generic unknown-field
        // error), with the element index in the reported path.
        let err = parse(
            "[service]\nbind = \"127.0.0.1:8443\"\n\n[[providers]]\nname = \"org/m\"\nhf_token = \"hf_pasted_in_array\"\n",
        )
        .unwrap_err();
        assert!(
            err.contains("OKK-CRED-CONFIG-KEY"),
            "unexpected error: {err}"
        );
        assert!(
            err.contains("providers[0].hf_token"),
            "path must carry the array index: {err}"
        );
        assert!(
            !err.contains("hf_pasted_in_array"),
            "refusal must never echo the value: {err}"
        );
    }

    #[test]
    fn numeric_counter_key_is_not_treated_as_credential() {
        // `max_tokens` matches the key pattern but carries an integer, so the
        // credential scan passes; strict unknown-field rejection still applies.
        let err = parse("[service]\nbind = \"127.0.0.1:8443\"\n\n[limits]\nmax_tokens = 512\n")
            .unwrap_err();
        assert!(err.contains("unknown field"), "unexpected error: {err}");
        assert!(
            !err.contains("OKK-CRED"),
            "unexpected credential refusal: {err}"
        );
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

    #[test]
    fn compatibility_matrix_rejects_non_certified_rows() {
        let matrix = parse_compatibility_matrix(
            r#"
            schema_version: "0.1"
            entries:
              - id: rtx3090-win11
                status: candidate
                gpu_model: "NVIDIA GeForce RTX 3090"
                compute_capability: "8.6"
                gpu_memory_gb: 24
                operating_system: "Windows 11 x64"
                driver_min: "570.74"
                driver_max: "570.99"
                cuda_runtime: "12.6"
                cublaslt: "12.6"
                nvml: "12.6"
                engine_version_min: "0.1.0"
                engine_version_max: "0.1.0"
                certification_run: "rel-evidence-001"
                notes: "candidate"
            "#,
        )
        .unwrap();

        let detected = DetectedRuntime {
            gpu_model: "NVIDIA GeForce RTX 3090".to_string(),
            compute_capability: "8.6".to_string(),
            driver_version: "570.74".to_string(),
            cuda_runtime_version: "12.6".to_string(),
            cublaslt_version: "12.6".to_string(),
            nvml_version: "12.6".to_string(),
        };

        let err = evaluate_runtime_compatibility(&matrix, &detected).unwrap_err();
        assert!(err.contains("compatibility fail-closed"));
    }

    #[test]
    fn compatibility_matrix_accepts_certified_rows() {
        let matrix = parse_compatibility_matrix(
            r#"
            schema_version: "0.1"
            entries:
              - id: rtx3090-win11
                status: certified
                gpu_model: "NVIDIA GeForce RTX 3090"
                compute_capability: "8.6"
                gpu_memory_gb: 24
                operating_system: "Windows 11 x64"
                driver_min: "570.74"
                driver_max: "570.99"
                cuda_runtime: "12.6"
                cublaslt: "12.6"
                nvml: "12.6"
                engine_version_min: "0.1.0"
                engine_version_max: "0.1.0"
                certification_run: "rel-evidence-001"
                notes: "certified"
            "#,
        )
        .unwrap();

        let detected = DetectedRuntime {
            gpu_model: "NVIDIA GeForce RTX 3090".to_string(),
            compute_capability: "8.6".to_string(),
            driver_version: "570.74".to_string(),
            cuda_runtime_version: "12.6".to_string(),
            cublaslt_version: "12.6".to_string(),
            nvml_version: "12.6".to_string(),
        };

        evaluate_runtime_compatibility(&matrix, &detected).unwrap();
    }
}
