//! `okakictl` — the okaki administration CLI (design §2.1, PB-11).
//!
//! The CLI is a client of the control plane, never a second implementation
//! of control-plane logic. Current surface:
//!
//! - `admission advisories <PLAN_JSON_FILE>` (PR-032, RT-ADM-008, PM-03):
//!   renders the structured advisories of a dry-run plan or plan-history
//!   record through the shared canonical renderer, so the CLI and the
//!   management API emit byte-identical, machine-readable JSON — never prose.
//! - `status` / `version` (PR-063, RT-ADMGT-001): thin reads of the
//!   management API (`GET /admin/v1/status`, `GET /admin/v1/version`),
//!   rendered verbatim (PM-03); one keep-alive connection is reused per
//!   invocation (NFR-P-001/005).
//! - `config show` (PR-063, RT-ADMGT-001; PR-067, design §12): prints the
//!   expanded effective configuration with per-value source markers
//!   (default/preset/file/env) and the expanded-values snapshot digest.
//!   `config preset <NAME>` expands a built-in preset to explicit TOML.
//! - `models list|import|status|delete|alias|load|unload` (PR-064b,
//!   RT-ADMGT-002): thin clients of the model-registry management surface
//!   (`/admin/v1/models`, `/admin/v1/aliases`). `models load <MODEL_ID>`
//!   names the registry row only — the daemon resolves the applied admission
//!   and issues the OD-12 locator (registry ID + SHA-256) itself, so the CLI
//!   can never load a model outside an applied plan (fail closed).

use std::process::ExitCode;

mod mgmt_client;

/// Management API default endpoint; matches `okaki-config`'s default bind
/// (`RootConfig::default_bind`, 127.0.0.1:8443).
const DEFAULT_ADDR: &str = "127.0.0.1:8443";

const USAGE: &str = "usage: okakictl [--addr <HOST:PORT>] <command> ...\n\
     commands:\n\
     \x20 status                    fetch the control-plane status document\n\
     \x20 version                   fetch the control-plane version document\n\
     \x20 config show [--preset <NAME>]\n\
     \x20                           print the expanded effective configuration\n\
     \x20 config preset <NAME>      expand a built-in preset to explicit TOML\n\
     \x20 codes                      print the stable error-code index (registry)\n\
     \x20 diag export [--output FILE]\n\
     \x20                           fetch a diagnostic bundle (OBS-004/005)\n\
     \x20 admission advisories <PLAN_JSON_FILE>\n\
     \x20                           render a dry-run plan's advisories as canonical JSON\n\
     \x20 models list               list registered models and their aliases\n\
     \x20 models import <MANIFEST_JSON_FILE> <STAGED_DIR>\n\
     \x20                           commit a staged, verified model into the registry\n\
     \x20 models status <MODEL_ID>  registry and load status of one model\n\
     \x20 models delete <MODEL_ID> --confirm\n\
     \x20                           delete a registry row and its staged files\n\
     \x20 models alias <ALIAS> <MODEL_ID> --confirm\n\
     \x20                           switch an alias to the given registry model ID\n\
     \x20 models load <MODEL_ID>    load a model through its applied admission\n\
     \x20 models unload <MODEL_ID> --confirm\n\
     \x20                           unload the loaded model";

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(message) => {
            eprintln!("okakictl: {message}");
            ExitCode::FAILURE
        }
    }
}

fn run() -> Result<(), String> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    // `--addr <HOST:PORT>` may appear before the subcommand; it selects the
    // management endpoint (default: the control plane's default bind).
    let mut addr = DEFAULT_ADDR.to_string();
    let mut rest = Vec::new();
    let mut args = args.into_iter();
    while let Some(arg) = args.next() {
        if arg == "--addr" {
            addr = args
                .next()
                .ok_or_else(|| "--addr requires a HOST:PORT value".to_string())?;
        } else {
            rest.push(arg);
            rest.extend(args);
            break;
        }
    }
    let mut commands = rest.into_iter();
    let Some(group) = commands.next() else {
        return Err(USAGE.to_string());
    };
    let command = commands.next().unwrap_or_default();
    match (group.as_str(), command.as_str()) {
        ("models", _) => models_command(&addr, &mut commands),
        ("admission", "advisories") => {
            let path = command_ok(&mut commands)?;
            admission_advisories(&path)
        }
        ("config", "show") => config_show(&mut commands),
        ("config", "preset") => {
            let name = command_ok(&mut commands)?;
            let expanded = okaki_config::presets::expand_preset(&name)
                .map_err(|err| format!("config preset {name}: {err}"))?;
            print!("{expanded}");
            Ok(())
        }
        ("codes", "") => {
            reject_extra(&mut commands, &group)?;
            // The registry generated from schema/errors.yaml is the single
            // source of truth (RT-ADMGT-004): every management-surface error
            // answers with one of these stable codes, so the index is rendered
            // from it rather than restated by hand.
            print!("{}", render_codes());
            Ok(())
        }
        ("diag", "export") => {
            let args: Vec<String> = commands.collect();
            let mut output: Option<String> = None;
            let mut i = 0;
            while i < args.len() {
                if args[i] == "--output" || args[i] == "-o" {
                    output =
                        Some(args.get(i + 1).cloned().ok_or_else(|| {
                            "diag export --output requires a file path".to_string()
                        })?);
                    i += 2;
                } else {
                    return Err(format!("unknown diag export option: {}\n{USAGE}", args[i]));
                }
            }
            if let Some(path) = output {
                let mut client = mgmt_client::MgmtClient::new(&addr).map_err(|e| e.to_string())?;
                let response = client
                    .get("/admin/v1/diag/export")
                    .map_err(|e| format!("GET /admin/v1/diag/export against {addr}: {e}"))?;
                if response.status != 200 {
                    return Err(format!(
                        "management API returned HTTP {} for /admin/v1/diag/export: {}",
                        response.status,
                        String::from_utf8_lossy(&response.body).trim()
                    ));
                }
                std::fs::write(&path, &response.body)
                    .map_err(|e| format!("writing diagnostic bundle to {path}: {e}"))?;
                eprintln!("diagnostic bundle written to {path}");
                Ok(())
            } else {
                fetch_verbatim(&addr, "/admin/v1/diag/export")
            }
        }
        ("status", "") | ("version", "") => {
            reject_extra(&mut commands, &group)?;
            let path = if group == "status" {
                "/admin/v1/status"
            } else {
                "/admin/v1/version"
            };
            fetch_verbatim(&addr, path)
        }
        _ => Err(format!("unknown command: {group} {command}\n{USAGE}")),
    }
}

fn render_codes() -> String {
    let mut out = format!(
        "{:<28} {:<12} {:<4} {}\n",
        "CODE", "COMPONENT", "HTTP", "EXPLANATION"
    );
    for spec in okaki_errors::codes::REGISTRY {
        out.push_str(&format!(
            "{:<28} {:<12} {:<4} {}\n",
            spec.code, spec.component, spec.http, spec.explanation
        ));
    }
    out
}

fn command_ok(commands: &mut impl Iterator<Item = String>) -> Result<String, String> {
    let path = commands
        .next()
        .ok_or_else(|| format!("missing required argument; {USAGE}"))?;
    reject_extra(commands, &path)?;
    Ok(path)
}

fn reject_extra(commands: &mut impl Iterator<Item = String>, context: &str) -> Result<(), String> {
    if let Some(extra) = commands.next() {
        return Err(format!(
            "unexpected extra argument {extra:?} after {context}"
        ));
    }
    Ok(())
}

/// Fetches a management-API document and renders the raw body to stdout.
/// Non-200 answers fail loudly with the status and the server's body on
/// stderr — the CLI never turns an error response into a success.
fn fetch_verbatim(addr: &str, path: &str) -> Result<(), String> {
    let mut client = mgmt_client::MgmtClient::new(addr).map_err(|err| err.to_string())?;
    let response = client
        .get(path)
        .map_err(|err| format!("GET {path} against {addr}: {err}"))?;
    render_response(response, path)
}

/// Renders a management-API response body verbatim to stdout; a non-200
/// status is an explicit CLI failure carrying the server's error document
/// (PM-03: the CLI never reformats server payloads or hides failures).
fn render_response(response: mgmt_client::MgmtResponse, what: &str) -> Result<(), String> {
    use std::io::Write;
    if response.status != 200 {
        let body = String::from_utf8_lossy(&response.body);
        return Err(format!(
            "management API returned HTTP {} for {what}: {}",
            response.status,
            body.trim()
        ));
    }
    let mut stdout = std::io::stdout().lock();
    stdout
        .write_all(&response.body)
        .and_then(|()| stdout.write_all(b"\n"))
        .and_then(|()| stdout.flush())
        .map_err(|err| format!("cannot write response to stdout: {err}"))?;
    Ok(())
}

/// The model-registry management surface (PR-064b, RT-ADMGT-002): a thin
/// client of `/admin/v1/models` and `/admin/v1/aliases` on the management
/// API. One client — and therefore one keep-alive connection — serves the
/// whole invocation (NFR-P-001/005).
fn models_command(addr: &str, commands: &mut impl Iterator<Item = String>) -> Result<(), String> {
    let sub = commands
        .next()
        .ok_or_else(|| format!("missing models subcommand; {USAGE}"))?;
    let mut client = mgmt_client::MgmtClient::new(addr).map_err(|err| err.to_string())?;
    match sub.as_str() {
        "list" => {
            reject_extra(commands, "models list")?;
            let response = client
                .get("/admin/v1/models/")
                .map_err(|err| format!("GET /admin/v1/models/ against {addr}: {err}"))?;
            render_response(response, "/admin/v1/models/")
        }
        "status" => {
            let model_id = next_arg(commands, "models status")?;
            let model_id = path_segment(&model_id)?;
            reject_extra(commands, "models status")?;
            let path = format!("/admin/v1/models/{model_id}/status");
            let response = client
                .get(&path)
                .map_err(|err| format!("GET {path} against {addr}: {err}"))?;
            render_response(response, &path)
        }
        "import" => {
            let manifest_path = next_arg(commands, "models import")?;
            let staged_dir = next_arg(commands, "models import")?;
            reject_extra(commands, "models import")?;
            let body = import_body(&manifest_path, &staged_dir)?;
            let response = client
                .post("/admin/v1/models/", body.as_bytes())
                .map_err(|err| format!("POST /admin/v1/models/ against {addr}: {err}"))?;
            render_response(response, "/admin/v1/models/")
        }
        "delete" => {
            let model_id = next_arg(commands, "models delete")?;
            let model_id = path_segment(&model_id)?;
            // Destructive deletes need an explicit flag here *and* the
            // server-side `confirm` body (RT-ADMGT-003): the CLI refuses to
            // send `confirm: true` on the operator's behalf.
            let flag = commands
                .next()
                .ok_or("`models delete` requires the --confirm flag")?;
            reject_extra(commands, "models delete")?;
            if flag != "--confirm" {
                return Err(format!(
                    "expected --confirm after the model ID, got {flag:?}"
                ));
            }
            let path = format!("/admin/v1/models/{model_id}");
            let response = client
                .delete(&path, br#"{"confirm":true}"#)
                .map_err(|err| format!("DELETE {path} against {addr}: {err}"))?;
            render_response(response, &path)
        }
        "alias" => {
            let alias_id = next_arg(commands, "models alias")?;
            let alias = path_segment(&alias_id)?;
            let model_id = next_arg(commands, "models alias")?;
            // Alias switches redirect inference (RT-ADMGT-003): require the
            // explicit flag here *and* the server-side `confirm` body.
            let flag = commands
                .next()
                .ok_or("`models alias` requires the --confirm flag")?;
            reject_extra(commands, "models alias")?;
            if flag != "--confirm" {
                return Err(format!(
                    "expected --confirm after the model ID, got {flag:?}"
                ));
            }
            let body = serde_json::json!({ "model_id": model_id, "confirm": true }).to_string();
            let path = format!("/admin/v1/aliases/{alias}");
            let response = client
                .post(&path, body.as_bytes())
                .map_err(|err| format!("POST {path} against {addr}: {err}"))?;
            render_response(response, &path)
        }
        "load" => {
            let model_id = next_arg(commands, "models load")?;
            let model_id = path_segment(&model_id)?;
            reject_extra(commands, "models load")?;
            let path = format!("/admin/v1/models/{model_id}/load");
            let response = client
                .post(&path, b"")
                .map_err(|err| format!("POST {path} against {addr}: {err}"))?;
            render_response(response, &path)
        }
        "unload" => {
            let model_id = next_arg(commands, "models unload")?;
            let model_id = path_segment(&model_id)?;
            // Evicting the loaded model is destructive (RT-ADMGT-003):
            // require the explicit flag here *and* the server-side
            // `confirm` body.
            let flag = commands
                .next()
                .ok_or("`models unload` requires the --confirm flag")?;
            reject_extra(commands, "models unload")?;
            if flag != "--confirm" {
                return Err(format!(
                    "expected --confirm after the model ID, got {flag:?}"
                ));
            }
            let path = format!("/admin/v1/models/{model_id}/unload");
            let response = client
                .post(&path, br#"{"confirm":true}"#)
                .map_err(|err| format!("POST {path} against {addr}: {err}"))?;
            render_response(response, &path)
        }
        other => Err(format!("unknown models subcommand: {other}\n{USAGE}")),
    }
}

fn next_arg(commands: &mut impl Iterator<Item = String>, context: &str) -> Result<String, String> {
    commands
        .next()
        .ok_or_else(|| format!("missing argument for {context}; {USAGE}"))
}

/// A URI path segment (registry model ID or alias). Registry IDs and aliases
/// are opaque tokens, but anything that could alter the HTTP request target —
/// control characters, whitespace, or the reserved `/ ? # %` characters — is
/// rejected locally instead of being transmitted for the server to re-derive.
fn path_segment(value: &str) -> Result<&str, String> {
    if value.is_empty() {
        return Err("empty path segment".to_string());
    }
    if value
        .bytes()
        .any(|b| b <= b' ' || b >= 0x7f || matches!(b, b'/' | b'?' | b'#' | b'%'))
    {
        return Err(format!(
            "invalid path segment {value:?}: contains whitespace, control, or reserved characters"
        ));
    }
    Ok(value)
}

/// Builds the `POST /admin/v1/models/` import body: the manifest document
/// (re-serialized after JSON validation — never forwarded byte-blind) plus
/// the absolute staged directory. The daemon re-verifies the staged files
/// against the manifest and rejects relative paths (SEC-007).
fn import_body(manifest_path: &str, staged_dir: &str) -> Result<String, String> {
    let text = std::fs::read_to_string(manifest_path)
        .map_err(|err| format!("cannot read {manifest_path}: {err}"))?;
    let manifest: serde_json::Value = serde_json::from_str(&text)
        .map_err(|err| format!("cannot parse manifest JSON in {manifest_path}: {err}"))?;
    Ok(serde_json::json!({ "manifest": manifest, "staged_dir": staged_dir }).to_string())
}

/// Prints the expanded effective configuration with source markers
/// Prints the expanded effective configuration with a per-value source
/// marker (design §12). Resolution order: built-in defaults, then the
/// `--preset` (or `OKAKI_CONFIG_PRESET`) preset, then the config file,
/// then `OKAKI_*` env overrides. Reading never creates the config file
/// (that is the daemon's `ensure_default_config` job), so a missing file
/// renders pure defaults. The closing digest covers expanded values only.
fn config_show(commands: &mut impl Iterator<Item = String>) -> Result<(), String> {
    let mut preset: Option<String> = std::env::var("OKAKI_CONFIG_PRESET").ok();
    while let Some(arg) = commands.next() {
        if arg == "--preset" {
            preset = Some(
                commands
                    .next()
                    .ok_or_else(|| "--preset requires a NAME value".to_string())?,
            );
        } else {
            return Err(format!(
                "unexpected extra argument {arg:?} after config show"
            ));
        }
    }
    let path = okaki_config::default_config_path();
    let file_text = if path.exists() {
        Some(
            std::fs::read_to_string(&path)
                .map_err(|err| format!("cannot read {}: {err}", path.display()))?,
        )
    } else {
        None
    };
    let resolved =
        okaki_config::presets::resolve_with(preset.as_deref(), file_text.as_deref(), |key| {
            std::env::var(key).ok()
        })
        .map_err(|err| format!("config show: {err}"))?;
    let preset_name = resolved.preset.as_ref().map(|(name, _)| name.as_str());
    let marker = |key: &'static str| resolved.source(key).display(preset_name);
    let config = &resolved.config;
    println!(
        "config path: {} ({})",
        path.display(),
        if file_text.is_some() {
            "file"
        } else {
            "missing"
        }
    );
    println!(
        "service.bind = {:?}  # source: {}",
        config.service.bind,
        marker("service.bind")
    );
    print_option(
        "engine.binary_path",
        config.engine.binary_path.as_deref(),
        &marker("engine.binary_path"),
    );
    print_option(
        "engine.matrix_path",
        config.engine.matrix_path.as_deref(),
        &marker("engine.matrix_path"),
    );
    print_option_u64(
        "engine.restart_window_secs",
        config.engine.restart_window_secs,
        &marker("engine.restart_window_secs"),
    );
    print_option_u32(
        "engine.restart_budget",
        config.engine.restart_budget,
        &marker("engine.restart_budget"),
    );
    println!(
        "config digest: {}  # expanded values only; preset name excluded",
        resolved.snapshot_digest()
    );
    Ok(())
}

fn print_option(name: &str, value: Option<&str>, source: &str) {
    match value {
        Some(value) => println!("{name} = {value:?}  # source: {source}"),
        None => println!("{name} = (unset)  # source: {source}"),
    }
}

fn print_option_u64(name: &str, value: Option<u64>, source: &str) {
    match value {
        Some(value) => println!("{name} = {value}  # source: {source}"),
        None => println!("{name} = (unset)  # source: {source}"),
    }
}

fn print_option_u32(name: &str, value: Option<u32>, source: &str) {
    match value {
        Some(value) => println!("{name} = {value}  # source: {source}"),
        None => println!("{name} = (unset)  # source: {source}"),
    }
}

fn admission_advisories(path: &str) -> Result<(), String> {
    let contents =
        std::fs::read_to_string(path).map_err(|err| format!("cannot read {path}: {err}"))?;
    let advisories = okaki_admission_planner::advisories_from_json(&contents)
        .map_err(|err| format!("cannot parse advisories from {path}: {err}"))?;
    // Byte-identical rendering (PM-03): the renderer output goes to stdout
    // verbatim — no trailing newline — so a byte comparison against the
    // management API's `advisories` payload succeeds. The explicit `flush`
    // reports buffered-write failures (e.g. a closed pipe) instead of
    // dropping the payload silently at process exit.
    use std::io::Write;
    let mut stdout = std::io::stdout().lock();
    stdout
        .write_all(okaki_admission_planner::canonical_advisories_json(&advisories).as_bytes())
        .map_err(|err| format!("cannot write advisories to stdout: {err}"))?;
    stdout
        .flush()
        .map_err(|err| format!("cannot flush advisories to stdout: {err}"))?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    #[test]
    fn path_segments_accept_registry_tokens_and_reject_injection_shapes() {
        for good in ["model-one", "org.repo_v2", "stable", "a.b-c_D1"] {
            assert_eq!(path_segment(good), Ok(good));
        }
        for bad in [
            "",
            "two words",
            "path/injection",
            "query?x=1",
            "frag#x",
            "pct%20x",
            "tab\tsep",
        ] {
            assert!(
                path_segment(bad).is_err(),
                "segment {bad:?} must be rejected"
            );
        }
    }

    #[test]
    fn import_body_wraps_a_valid_manifest_with_the_staged_dir() {
        let dir = std::env::temp_dir().join(format!("okakictl-import-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let manifest_path = dir.join("manifest.json");
        let mut file = std::fs::File::create(&manifest_path).unwrap();
        file.write_all(br#"{"model_id":"m1","format":"gguf"}"#)
            .unwrap();
        drop(file);
        let body = import_body(manifest_path.to_str().unwrap(), r"C:\models\staged\m1").unwrap();
        let parsed: serde_json::Value = serde_json::from_str(&body).unwrap();
        assert_eq!(parsed["manifest"]["model_id"], "m1");
        assert_eq!(parsed["staged_dir"], r"C:\models\staged\m1");
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn codes_index_renders_every_registry_entry_once() {
        let rendered = render_codes();
        for spec in okaki_errors::codes::REGISTRY {
            assert!(
                rendered.contains(spec.code),
                "registry code {code} missing from index",
                code = spec.code
            );
            assert_eq!(
                rendered.matches(spec.code).count(),
                1,
                "registry code {code} rendered more than once",
                code = spec.code
            );
        }
        // The management-surface codes the sweep verified stay in the index.
        for code in [
            okaki_errors::codes::OKK_ADM_0001,
            okaki_errors::codes::OKK_MDL_GATE_ACCEPTANCE_REQUIRED,
        ] {
            assert!(rendered.contains(code), "expected {code} in code index");
        }
    }

    #[test]
    fn import_body_rejects_a_missing_or_invalid_manifest() {
        let err = import_body("definitely-missing.json", r"C:\models\staged").unwrap_err();
        assert!(err.contains("cannot read"), "unexpected error: {err}");
        let dir = std::env::temp_dir().join(format!("okakictl-import-bad-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let manifest_path = dir.join("manifest.json");
        std::fs::write(&manifest_path, b"not json{").unwrap();
        let err = import_body(manifest_path.to_str().unwrap(), r"C:\models\staged").unwrap_err();
        assert!(
            err.contains("cannot parse manifest JSON"),
            "unexpected error: {err}"
        );
        std::fs::remove_dir_all(&dir).unwrap();
    }
}
