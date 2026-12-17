//! PR-032 golden tests (PM-03): `okakictl admission advisories` must emit
//! byte-identical canonical JSON for the same advisory data the plan-history
//! API renders — same fixture, same bytes, no prose.

use std::process::Command;

const GOLDEN: &str =
    include_str!("../../../crates/admission-planner/tests/golden/advisories_canonical.json");

fn temp_plan_file(name: &str, contents: &str) -> std::path::PathBuf {
    let path = std::env::temp_dir().join(format!(
        "okakictl-advisories-{name}-{}.json",
        std::process::id()
    ));
    std::fs::write(&path, contents).expect("write temp plan file");
    path
}

fn render(path: &std::path::Path) -> std::process::Output {
    Command::new(env!("CARGO_BIN_EXE_okakictl"))
        .arg("admission")
        .arg("advisories")
        .arg(path)
        .output()
        .expect("run okakictl")
}

#[test]
fn advisories_array_renders_identically_to_the_golden_fixture() {
    let path = temp_plan_file("array", GOLDEN);
    let output = render(&path);
    assert!(
        output.status.success(),
        "stderr: {}",
        String::from_utf8_lossy(&output.stderr)
    );
    assert_eq!(
        String::from_utf8(output.stdout).expect("utf-8 stdout"),
        format!("{GOLDEN}\n"),
        "CLI output must be the canonical renderer bytes verbatim"
    );
    std::fs::remove_file(&path).ok();
}

#[test]
fn dry_run_plan_warnings_render_identically_to_the_golden_fixture() {
    // The Appendix A.3 dry-run plan shape: advisories live under `warnings`.
    let plan = format!("{{\"plan_id\": \"p1\", \"warnings\": {GOLDEN}}}");
    let path = temp_plan_file("plan", &plan);
    let output = render(&path);
    assert!(
        output.status.success(),
        "stderr: {}",
        String::from_utf8_lossy(&output.stderr)
    );
    assert_eq!(
        String::from_utf8(output.stdout).expect("utf-8 stdout"),
        format!("{GOLDEN}\n"),
        "plan-history detail envelope must render the same bytes"
    );
    std::fs::remove_file(&path).ok();
}

#[test]
fn invalid_input_fails_closed() {
    let path = temp_plan_file("invalid", "{\"no_advisories\": true}");
    let output = render(&path);
    assert!(!output.status.success());
    assert!(String::from_utf8_lossy(&output.stderr).contains("okakictl:"));
    std::fs::remove_file(&path).ok();
}

#[test]
fn missing_arguments_print_usage() {
    let output = Command::new(env!("CARGO_BIN_EXE_okakictl"))
        .output()
        .expect("run okakictl");
    assert!(!output.status.success());
    assert!(String::from_utf8_lossy(&output.stderr).contains("usage: okakictl"));
}
