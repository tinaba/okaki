//! `okakictl` — the okaki administration CLI (design §2.1, PB-11).
//!
//! The CLI is a client of the control plane, never a second implementation
//! of control-plane logic. Current surface (PR-032, RT-ADM-008, PM-03):
//! `admission advisories` renders the structured advisories
//! (`{suggestion_kind, field, target_value, expected_effect, kb_id}`) of a
//! dry-run plan or plan-history record through the shared canonical
//! renderer, so the CLI and the management API emit byte-identical,
//! machine-readable JSON — never prose.

use std::process::ExitCode;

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
    let mut args = std::env::args().skip(1);
    let (group, command, path) = match (args.next(), args.next(), args.next()) {
        (Some(group), Some(command), Some(path)) => (group, command, path),
        _ => {
            return Err("usage: okakictl admission advisories <PLAN_JSON_FILE>\n\
                 renders the structured advisories of a dry-run plan or \
                 plan-history record as canonical JSON"
                .to_string())
        }
    };
    if args.next().is_some() {
        return Err(format!("unexpected extra argument after {path}"));
    }
    if group != "admission" || command != "advisories" {
        return Err(format!("unknown command: {group} {command}"));
    }
    let contents =
        std::fs::read_to_string(&path).map_err(|err| format!("cannot read {path}: {err}"))?;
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
