//! Config presets and layered resolution (design §12, PR-067).
//!
//! Presets are versioned data files shipped with the crate
//! (`crates/config/presets/*.toml`, embedded with `include_str!`).
//! `okakictl config preset <name>` expands one into explicit TOML values;
//! `config show` resolves defaults, then preset, then the config file,
//! then `OKAKI_*` environment overrides, and reports the source of every
//! value. Resolution is fail-closed: an unknown preset, unknown key,
//! credential-pattern key, bad value type, or non-loopback bind rejects
//! the whole resolution — never a partial fallback.
//!
//! The snapshot digest hashes the *expanded values only* — never the
//! preset name or revision — through the shared canonical-JSON digest
//! (`okaki-plan-digest`), so a preset revision that changes values
//! invalidates prior admission plans through the normal RT-ADM-007 path
//! while a pure rename does not.

use crate::{validate_bind, RootConfig};
use serde::Deserialize;
use std::collections::BTreeMap;

/// Where one resolved value came from, in resolution order.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ValueSource {
    Default,
    Preset,
    File,
    Env,
}

impl ValueSource {
    /// Display form used by `config show` source markers.
    pub fn display(&self, preset_name: Option<&str>) -> String {
        match self {
            Self::Default => "default".to_owned(),
            Self::Preset => match preset_name {
                Some(name) => format!("preset {name}"),
                None => "preset".to_owned(),
            },
            Self::File => "file".to_owned(),
            Self::Env => "env".to_owned(),
        }
    }
}

/// The built-in presets, by name. Adding one is a data-file change
/// (review PM-02); the loader is closed over this list.
pub const PRESET_NAMES: [&str; 2] = ["rtx-3090-24g", "conservative"];

fn preset_text(name: &str) -> Option<&'static str> {
    match name {
        "rtx-3090-24g" => Some(include_str!("../presets/rtx-3090-24g.toml")),
        "conservative" => Some(include_str!("../presets/conservative.toml")),
        _ => None,
    }
}

/// Partial `[service]` section for preset/file layers: every key optional
/// so a layer only overrides what it names. Unknown keys are rejected.
#[derive(Clone, Debug, Default, Deserialize, PartialEq, Eq)]
#[serde(deny_unknown_fields, default)]
struct PartialService {
    bind: Option<String>,
}

/// Partial `[engine]` section for preset/file layers.
#[derive(Clone, Debug, Default, Deserialize, PartialEq, Eq)]
#[serde(deny_unknown_fields, default)]
struct PartialEngine {
    binary_path: Option<String>,
    matrix_path: Option<String>,
    restart_window_secs: Option<u64>,
    restart_budget: Option<u32>,
}

/// A preset data file: metadata plus the layers it contributes.
#[derive(Clone, Debug, Deserialize)]
#[serde(deny_unknown_fields)]
struct PresetFile {
    preset: PresetMeta,
    #[serde(default)]
    service: Option<PartialService>,
    #[serde(default)]
    engine: Option<PartialEngine>,
}

#[derive(Clone, Debug, Deserialize)]
#[serde(deny_unknown_fields)]
struct PresetMeta {
    name: String,
    revision: u32,
}

/// A config-file layer, parsed strictly the same way as presets.
#[derive(Clone, Debug, Default, Deserialize)]
#[serde(deny_unknown_fields, default)]
struct FileConfig {
    service: Option<PartialService>,
    engine: Option<PartialEngine>,
}

/// The result of layered resolution: the effective config plus the source
/// of every value and the preset identity used (if any).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ResolvedConfig {
    pub config: RootConfig,
    pub sources: BTreeMap<&'static str, ValueSource>,
    pub preset: Option<(String, u32)>,
}

impl ResolvedConfig {
    /// SHA-256 hex digest of the expanded values only (canonical JSON via
    /// `okaki-plan-digest`). The preset name and revision are excluded:
    /// two resolutions that expand to the same values digest identically.
    pub fn snapshot_digest(&self) -> String {
        let engine = &self.config.engine;
        let document = serde_json::json!({
            "engine": {
                "binary_path": engine.binary_path,
                "matrix_path": engine.matrix_path,
                "restart_budget": engine.restart_budget,
                "restart_window_secs": engine.restart_window_secs,
            },
            "service": {
                "bind": self.config.service.bind,
            },
        });
        okaki_plan_digest::canonical_digest(&document)
    }

    /// Source marker for one value, e.g. `service.bind`.
    pub fn source(&self, key: &'static str) -> ValueSource {
        self.sources
            .get(key)
            .copied()
            .unwrap_or(ValueSource::Default)
    }
}

fn parse_preset(name: &str) -> Result<PresetFile, String> {
    let text = preset_text(name).ok_or_else(|| {
        format!(
            "unknown config preset '{name}'; known presets: {}",
            PRESET_NAMES.join(", ")
        )
    })?;
    credentials::reject_credential_keys(text).map_err(|e| e.to_string())?;
    let preset: PresetFile =
        toml::from_str(text).map_err(|e| format!("preset '{name}' is malformed: {e}"))?;
    if preset.preset.name != name {
        return Err(format!(
            "preset '{name}' declares name '{}'; refusing mismatched preset data",
            preset.preset.name
        ));
    }
    if preset.preset.revision == 0 {
        return Err(format!("preset '{name}' revision must be >= 1"));
    }
    Ok(preset)
}

/// Expand a built-in preset to explicit TOML text (sugar only; this does
/// not write the config file). Set values only, in deterministic order.
pub fn expand_preset(name: &str) -> Result<String, String> {
    let preset = parse_preset(name)?;
    let mut out = format!(
        "# preset {} (revision {}) expanded to explicit TOML values\n\
         # preset names never enter the admission snapshot digest (design §12)\n",
        preset.preset.name, preset.preset.revision
    );
    if let Some(service) = &preset.service {
        if service.bind.is_some() {
            out.push_str("\n[service]\n");
            if let Some(bind) = &service.bind {
                out.push_str(&format!("bind = {bind:?}\n"));
            }
        }
    }
    if let Some(engine) = &preset.engine {
        if engine.binary_path.is_some()
            || engine.matrix_path.is_some()
            || engine.restart_window_secs.is_some()
            || engine.restart_budget.is_some()
        {
            out.push_str("\n[engine]\n");
            if let Some(value) = &engine.binary_path {
                out.push_str(&format!("binary_path = {value:?}\n"));
            }
            if let Some(value) = &engine.matrix_path {
                out.push_str(&format!("matrix_path = {value:?}\n"));
            }
            if let Some(value) = engine.restart_budget {
                out.push_str(&format!("restart_budget = {value}\n"));
            }
            if let Some(value) = engine.restart_window_secs {
                out.push_str(&format!("restart_window_secs = {value}\n"));
            }
        }
    }
    Ok(out)
}

fn parse_file_layer(text: &str) -> Result<FileConfig, String> {
    credentials::reject_credential_keys(text).map_err(|e| e.to_string())?;
    toml::from_str(text).map_err(|e| e.to_string())
}

fn apply_service(
    config: &mut RootConfig,
    sources: &mut BTreeMap<&'static str, ValueSource>,
    layer: &PartialService,
    source: ValueSource,
) {
    if let Some(bind) = &layer.bind {
        config.service.bind = bind.clone();
        sources.insert("service.bind", source);
    }
}

fn apply_engine(
    config: &mut RootConfig,
    sources: &mut BTreeMap<&'static str, ValueSource>,
    layer: &PartialEngine,
    source: ValueSource,
) {
    let engine = &mut config.engine;
    if let Some(value) = &layer.binary_path {
        engine.binary_path = Some(value.clone());
        sources.insert("engine.binary_path", source);
    }
    if let Some(value) = &layer.matrix_path {
        engine.matrix_path = Some(value.clone());
        sources.insert("engine.matrix_path", source);
    }
    if let Some(value) = layer.restart_window_secs {
        engine.restart_window_secs = Some(value);
        sources.insert("engine.restart_window_secs", source);
    }
    if let Some(value) = layer.restart_budget {
        engine.restart_budget = Some(value);
        sources.insert("engine.restart_budget", source);
    }
}

/// Resolve the effective configuration from defaults, an optional preset,
/// an optional config-file text, and environment overrides read through
/// `env`. Fails closed on any malformed layer or non-loopback bind.
pub fn resolve_with(
    preset: Option<&str>,
    file_text: Option<&str>,
    env: impl Fn(&str) -> Option<String>,
) -> Result<ResolvedConfig, String> {
    let mut config = RootConfig::default();
    let mut sources: BTreeMap<&'static str, ValueSource> = BTreeMap::new();
    for key in [
        "service.bind",
        "engine.binary_path",
        "engine.matrix_path",
        "engine.restart_window_secs",
        "engine.restart_budget",
    ] {
        sources.insert(key, ValueSource::Default);
    }

    let mut preset_identity: Option<(String, u32)> = None;
    if let Some(name) = preset {
        let parsed = parse_preset(name)?;
        preset_identity = Some((parsed.preset.name.clone(), parsed.preset.revision));
        if let Some(service) = &parsed.service {
            apply_service(&mut config, &mut sources, service, ValueSource::Preset);
        }
        if let Some(engine) = &parsed.engine {
            apply_engine(&mut config, &mut sources, engine, ValueSource::Preset);
        }
    }

    if let Some(text) = file_text {
        let layer = parse_file_layer(text)?;
        if let Some(service) = &layer.service {
            apply_service(&mut config, &mut sources, service, ValueSource::File);
        }
        if let Some(engine) = &layer.engine {
            apply_engine(&mut config, &mut sources, engine, ValueSource::File);
        }
    }

    if let Some(bind) = env("OKAKI_SERVICE_BIND") {
        config.service.bind = bind;
        sources.insert("service.bind", ValueSource::Env);
    }
    if let Some(value) = env("OKAKI_ENGINE_BINARY_PATH") {
        config.engine.binary_path = Some(value);
        sources.insert("engine.binary_path", ValueSource::Env);
    }
    if let Some(value) = env("OKAKI_ENGINE_MATRIX_PATH") {
        config.engine.matrix_path = Some(value);
        sources.insert("engine.matrix_path", ValueSource::Env);
    }
    if let Some(value) = env("OKAKI_ENGINE_RESTART_WINDOW_SECS") {
        let parsed: u64 = value
            .parse()
            .map_err(|_| format!("OKAKI_ENGINE_RESTART_WINDOW_SECS '{value}' is not a u64"))?;
        config.engine.restart_window_secs = Some(parsed);
        sources.insert("engine.restart_window_secs", ValueSource::Env);
    }
    if let Some(value) = env("OKAKI_ENGINE_RESTART_BUDGET") {
        let parsed: u32 = value
            .parse()
            .map_err(|_| format!("OKAKI_ENGINE_RESTART_BUDGET '{value}' is not a u32"))?;
        config.engine.restart_budget = Some(parsed);
        sources.insert("engine.restart_budget", ValueSource::Env);
    }

    validate_bind(&config.service.bind)?;
    Ok(ResolvedConfig {
        config,
        sources,
        preset: preset_identity,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::EngineConfig;

    fn no_env(_: &str) -> Option<String> {
        None
    }

    #[test]
    fn defaults_only_resolve_with_default_sources() {
        let resolved = resolve_with(None, None, no_env).unwrap();
        assert_eq!(resolved.config.service.bind, "127.0.0.1:8443");
        assert_eq!(resolved.config.engine, EngineConfig::default());
        assert_eq!(resolved.source("service.bind"), ValueSource::Default);
        assert!(resolved.preset.is_none());
    }

    #[test]
    fn preset_expands_to_explicit_toml() {
        let expanded = expand_preset("rtx-3090-24g").unwrap();
        assert!(expanded.contains("restart_window_secs = 60"));
        assert!(expanded.contains("restart_budget = 3"));
        assert!(!expanded.contains("[preset]"));
    }

    #[test]
    fn unknown_preset_fails_closed() {
        assert!(expand_preset("nope").is_err());
        assert!(resolve_with(Some("nope"), None, no_env).is_err());
    }

    #[test]
    fn preset_layers_under_file_and_env() {
        let file = "[engine]\nrestart_budget = 9\n";
        let resolved = resolve_with(Some("rtx-3090-24g"), Some(file), |key| {
            (key == "OKAKI_ENGINE_RESTART_WINDOW_SECS").then(|| "42".to_owned())
        })
        .unwrap();
        assert_eq!(resolved.config.engine.restart_budget, Some(9));
        assert_eq!(resolved.config.engine.restart_window_secs, Some(42));
        assert_eq!(resolved.source("engine.restart_budget"), ValueSource::File);
        assert_eq!(
            resolved.source("engine.restart_window_secs"),
            ValueSource::Env
        );
        assert_eq!(
            resolved.preset.as_ref().map(|(n, _)| n.as_str()),
            Some("rtx-3090-24g")
        );
    }

    #[test]
    fn unknown_file_key_fails_closed() {
        assert!(resolve_with(None, Some("[engine]\nwarmed = true\n"), no_env).is_err());
    }

    #[test]
    fn non_loopback_bind_in_file_fails_closed() {
        assert!(resolve_with(None, Some("[service]\nbind = \"0.0.0.0:8443\"\n"), no_env).is_err());
    }

    #[test]
    fn bad_env_number_fails_closed() {
        assert!(
            resolve_with(None, None, |key| (key == "OKAKI_ENGINE_RESTART_BUDGET")
                .then(|| "many".to_owned()),)
            .is_err()
        );
    }

    #[test]
    fn digest_excludes_preset_name_and_revision() {
        let via_preset = resolve_with(Some("rtx-3090-24g"), None, no_env).unwrap();
        // Same expanded values spelled as file text must digest identically.
        let via_file = resolve_with(
            None,
            Some("[engine]\nrestart_window_secs = 60\nrestart_budget = 3\n"),
            no_env,
        )
        .unwrap();
        assert_eq!(via_preset.snapshot_digest(), via_file.snapshot_digest());
        let other = resolve_with(Some("conservative"), None, no_env).unwrap();
        assert_ne!(via_preset.snapshot_digest(), other.snapshot_digest());
    }

    #[test]
    fn digest_is_lower_hex64_and_deterministic() {
        let first = resolve_with(None, None, no_env).unwrap().snapshot_digest();
        let second = resolve_with(None, None, no_env).unwrap().snapshot_digest();
        assert_eq!(first, second);
        assert_eq!(first.len(), 64);
        assert!(first
            .chars()
            .all(|c| c.is_ascii_digit() || ('a'..='f').contains(&c)));
    }

    #[test]
    fn preset_names_list_matches_expansion() {
        for name in PRESET_NAMES {
            assert!(expand_preset(name).is_ok(), "{name} must expand");
            assert!(resolve_with(Some(name), None, no_env)
                .unwrap()
                .preset
                .is_some());
        }
    }
}
