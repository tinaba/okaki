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
//! - `config show` (PR-063, RT-ADMGT-001): prints the expanded effective
//!   configuration with source markers (defaults/file), per design §13.
//!   Preset and env sourcing land with the preset system (design §13, PM-02).

use std::process::ExitCode;

mod mgmt_client;

/// Management API default endpoint; matches `okaki-config`'s default bind
/// (`RootConfig::default_bind`, 127.0.0.1:8443).
const DEFAULT_ADDR: &str = "127.0.0.1:8443";

const USAGE: &str = "usage: okakictl [--addr <HOST:PORT>] <command> ...\n\
     commands:\n\
     \x20 status                    fetch the control-plane status document\n\
     \x20 version                   fetch the control-plane version document\n\
     \x20 config show               print the expanded effective configuration\n\
     \x20 admission advisories <PLAN_JSON_FILE>\n\
     \x20                           render a dry-run plan's advisories as canonical JSON";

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
        ("admission", "advisories") => {
            let path = command_ok(&mut commands)?;
            admission_advisories(&path)
        }
        ("config", "show") => {
            reject_extra(&mut commands, "config show")?;
            config_show()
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
    use std::io::Write;
    if response.status != 200 {
        let body = String::from_utf8_lossy(&response.body);
        return Err(format!(
            "management API returned HTTP {} for {path}: {}",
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

/// Prints the expanded effective configuration with source markers
/// (design §13). Preset and env markers are reserved for the preset system;
/// today every value is sourced from the config file or the built-in
/// defaults. Reading never creates the config file (that is the daemon's
/// `ensure_default_config` job), so a missing file renders pure defaults.
fn config_show() -> Result<(), String> {
    let path = okaki_config::default_config_path();
    let (config, source) = if path.exists() {
        let text = std::fs::read_to_string(&path)
            .map_err(|err| format!("cannot read {}: {err}", path.display()))?;
        let config = okaki_config::parse(&text)
            .map_err(|err| format!("cannot parse {}: {err}", path.display()))?;
        (config, "file")
    } else {
        (okaki_config::RootConfig::default(), "default")
    };
    let engine = &config.engine;
    println!("config path: {} ({source})", path.display());
    println!(
        "service.bind = {:?}  # source: {source}",
        config.service.bind
    );
    print_option("engine.binary_path", engine.binary_path.as_deref(), source);
    print_option("engine.matrix_path", engine.matrix_path.as_deref(), source);
    print_option_u64(
        "engine.restart_window_secs",
        engine.restart_window_secs,
        source,
    );
    print_option_u32("engine.restart_budget", engine.restart_budget, source);
    Ok(())
}

fn print_option(name: &str, value: Option<&str>, source: &str) {
    match value {
        Some(value) => println!("{name} = {value:?}  # source: {source}"),
        None => println!("{name} = (unset)  # source: default"),
    }
}

fn print_option_u64(name: &str, value: Option<u64>, source: &str) {
    match value {
        Some(value) => println!("{name} = {value}  # source: {source}"),
        None => println!("{name} = (unset)  # source: default"),
    }
}

fn print_option_u32(name: &str, value: Option<u32>, source: &str) {
    match value {
        Some(value) => println!("{name} = {value}  # source: {source}"),
        None => println!("{name} = (unset)  # source: default"),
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
