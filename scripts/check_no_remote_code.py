#!/usr/bin/env python3
"""Remote-code absence gate (PR-062, RT-MOD-007, design §8).

okaki ships no dynamic model-code execution path: there is no
`trust_remote_code`-equivalent, no embedded scripting/Python runtime, and no
plugin surface for model artifacts (design §8: "trust_remote_code-equivalent
execution does not exist in the codebase"). This gate keeps that invariant
true as the dependency graph and source tree grow, and fails CI (exit 1) on:

  1. a banned dynamic-language/embedded-runtime dependency (pyo3, rustpython,
     mlua, rhai, boa_engine, deno_core, quickjs, ...) appearing in any
     Cargo.toml or in Cargo.lock (transitive inclusion counts);
  2. the literal `trust_remote_code` (case-insensitive) in product or build
     sources (crates/, apps/, engine/, proto/, schema/, scripts/, plus root
     manifests) — the name itself must never appear outside docs and the
     gate's own exemption list, so a future "just toggle it" path cannot
     land silently.

Dependency declarations are read as TOML (never line regexes), so renamed
(`package = "..."`) and table-style declarations are resolved and commented-
out text never flags. Both Cargo spellings of the dev/build tables
(`dev-dependencies` and `dev_dependencies`, likewise for build) are scanned.
This requires Python 3.11+ (`tomllib`); CI uses the ubuntu-latest default
interpreter, and `--self-test` exercises the scan with synthetic fixtures. A
manifest the parser cannot read is a gate FAILURE, never a silent skip: the
gate fails closed, so an unverified declaration can never pass unnoticed.

Docs (docs/) legitimately discuss the concept normatively and are not
scanned; this script is exempt by path. Additions to BANNED_DEPS or new
exemptions are a reviewed decision, not a convenience edit: the banned list
mirrors design §7's library table (no dynamic-runtime rows are approved).
"""
from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

try:
    import tomllib  # Python 3.11+
except ModuleNotFoundError:  # pragma: no cover — reported, never guessed
    tomllib = None

ROOT = Path(__file__).resolve().parent.parent

# Embedded scripting/Python/JS runtime bindings. Mirrors design §7: the
# approved library table has no dynamic-runtime row, so any of these names
# in the dependency graph is a reviewed-decision violation, never a config.
BANNED_DEPS = {
    "pyo3",
    "rustpython",
    "mlua",
    "rhai",
    "boa_engine",
    "deno_core",
    "deno_runtime",
    "quickjs",
    "rlua",
    "lua",
}

# Source areas scanned for the trust_remote_code literal (product, engine,
# protocol, schema, governance scripts, root manifests). docs/ discusses the
# concept normatively and is deliberately out of scope.
SCAN_DIRS = ("crates", "apps", "engine", "proto", "schema", "scripts")
SCAN_EXTENSIONS = {
    ".rs", ".toml", ".yaml", ".yml", ".json", ".cpp", ".cc", ".c",
    ".h", ".hpp", ".py", ".proto", ".md", ".sh", ".cmake",
}
# CMake build sources are named CMakeLists.txt; match by filename rather
# than by extension so every .txt file is not swept in.
SCAN_FILENAMES = {"CMakeLists.txt"}
SELF_EXEMPT = {Path("scripts/check_no_remote_code.py")}
# Same convention as the runbook gate: a file may declare an exemption with
# this marker for legitimate normative mentions (e.g. schema rationale text).
EXEMPT_MARK = "remote-code-gate: exempt"
TRUST_REMOTE_CODE = re.compile(r"trust_remote_code", re.IGNORECASE)


def tracked_files() -> list[Path]:
    out = subprocess.run(
        ["git", "ls-files"],
        cwd=ROOT,
        capture_output=True,
        text=True,
        check=True,
    )
    return [ROOT / line for line in out.stdout.splitlines() if line]


def _iter_dep_tables(manifest: dict):
    """Yield (section name, table) for every dependency table in a manifest.

    Covers regular, dev, and build dependencies, their target-specific
    variants, and the workspace table — the forms Cargo allows declarations
    in. Cargo accepts both the hyphenated and the underscored spelling of
    the dev/build tables, so both are scanned; skipping one spelling let a
    banned declaration hide there until the lockfile happened to record it.
    Commented-out text is invisible to the TOML parser, so it never flags
    (a line-regex scanner did).
    """
    sections = (
        "dependencies",
        "dev-dependencies",
        "dev_dependencies",
        "build-dependencies",
        "build_dependencies",
    )
    for section in sections:
        deps = manifest.get(section)
        if isinstance(deps, dict):
            yield section, deps
    targets = manifest.get("target")
    if isinstance(targets, dict):
        for target_name, target in targets.items():
            if not isinstance(target, dict):
                continue
            for section in sections:
                deps = target.get(section)
                if isinstance(deps, dict):
                    yield f"target.{target_name}.{section}", deps
    workspace = manifest.get("workspace")
    if isinstance(workspace, dict):
        deps = workspace.get("dependencies")
        if isinstance(deps, dict):
            yield "workspace.dependencies", deps


def _declared_package(dep_key: str, dep_value) -> str:
    """Resolve the package a dependency entry actually pulls in.

    Handles the version-string form (`serde = "1"`), the renamed table form
    (`x = { package = "pyo3" }`), and the plain table form (the key is the
    package name).
    """
    if isinstance(dep_value, dict):
        package = dep_value.get("package")
        if isinstance(package, str):
            return package
    return dep_key


def banned_in_manifest(manifest: dict) -> list[tuple[str, str, str]]:
    """(section, declared key, resolved package) for every banned dep."""
    found = []
    for section, deps in _iter_dep_tables(manifest):
        for dep_key, dep_value in deps.items():
            package = _declared_package(dep_key, dep_value)
            if package in BANNED_DEPS:
                found.append((section, dep_key, package))
    return found


def banned_in_lock(lock: dict) -> list[str]:
    """Banned package names resolved in Cargo.lock.

    Cargo records lockfile package names as values of the `name` key inside
    `[[package]]` tables, so a transitive inclusion is only visible by
    reading the parsed structure (a line-regex scanner missed it).
    """
    packages = lock.get("package")
    if not isinstance(packages, list):
        return []
    names = {
        pkg.get("name")
        for pkg in packages
        if isinstance(pkg, dict) and isinstance(pkg.get("name"), str)
    }
    return sorted(names & BANNED_DEPS)


def check_banned_deps(files: list[Path]) -> list[str]:
    problems: list[str] = []
    for path in files:
        if path.name not in ("Cargo.toml", "Cargo.lock"):
            continue
        rel = path.relative_to(ROOT).as_posix()
        try:
            data = tomllib.loads(path.read_text(encoding="utf-8", errors="replace"))
        except (OSError, ValueError) as exc:
            # Fail closed: a manifest this gate cannot parse is a gate
            # failure, never a silent skip. Cargo may accept manifest syntax
            # this interpreter's tomllib rejects (e.g. newer TOML forms), so
            # the remedy is to upgrade the parser or normalize the syntax —
            # not to pass an unverified manifest.
            problems.append(
                f"{rel}: cannot parse for the dependency gate ({exc}); the "
                "gate fails closed rather than skip an unverified manifest"
            )
            continue
        if path.name == "Cargo.lock":
            for name in banned_in_lock(data):
                problems.append(
                    f"{rel}: banned dependency '{name}' resolved in the "
                    "lockfile (transitive inclusion counts) — design §7 "
                    "approves no dynamic-runtime library; a violation needs "
                    "a recorded owner decision, not an edit here"
                )
            continue
        for section, dep_key, package in banned_in_manifest(data):
            alias = f" (declared as '{dep_key}')" if dep_key != package else ""
            problems.append(
                f"{rel} [{section}]: banned dependency '{package}'{alias} — "
                "design §7 approves no dynamic-runtime library; a violation "
                "needs a recorded owner decision, not an edit here"
            )
    return problems


def check_trust_remote_code(files: list[Path]) -> list[str]:
    problems: list[str] = []
    for path in files:
        rel = path.relative_to(ROOT)
        if rel in SELF_EXEMPT:
            continue
        scanned = path.suffix in SCAN_EXTENSIONS or path.name in SCAN_FILENAMES
        in_scan_dir = rel.parts[0] in SCAN_DIRS or (
            len(rel.parts) == 1 and scanned
        )
        if not in_scan_dir or not scanned:
            continue
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        if EXEMPT_MARK in text:
            continue
        for i, line in enumerate(text.splitlines(), 1):
            if TRUST_REMOTE_CODE.search(line):
                problems.append(
                    f"{rel.as_posix()}:{i}: 'trust_remote_code' literal in "
                    "scanned sources — okaki has no remote-model-code "
                    "execution path (RT-MOD-007); docs may discuss the "
                    "concept, code may not name it"
                )
    return problems


def self_test() -> int:
    """Synthetic fixtures for the dependency scan (run: --self-test).

    Covers the review-found gaps: lockfile package names as values, renamed
    (aliased) dependencies, table-style declarations, target-specific and
    workspace tables, underscored (`dev_dependencies`/`build_dependencies`)
    table spellings, and commented-out declarations that must NOT flag.
    """
    failures: list[str] = []

    def expect(condition: bool, label: str) -> None:
        if not condition:
            failures.append(label)

    manifest = tomllib.loads(
        """
        [dependencies]
        serde = "1"
        tokio = { package = "pyo3", version = "0.28" }

        [target.'cfg(unix)'.dependencies]
        rhai = "1"

        [dev-dependencies]
        helper = { version = "1", default-features = false }

        [workspace.dependencies]
        mlua = "0.10"
        """
    )
    found = {(section, key, pkg) for section, key, pkg in banned_in_manifest(manifest)}
    expect(("dependencies", "tokio", "pyo3") in found, "renamed alias not caught")
    expect(any(pkg == "rhai" for _, _, pkg in found), "target-specific not caught")
    expect(
        ("workspace.dependencies", "mlua", "mlua") in found,
        "workspace table not caught",
    )
    expect(
        not any(pkg in {"serde", "helper"} for _, _, pkg in found),
        "innocent dependency flagged",
    )

    lock = tomllib.loads(
        """
        version = 3

        [[package]]
        name = "serde"

        [[package]]
        name = "pyo3"
        """
    )
    expect(banned_in_lock(lock) == ["pyo3"], "lockfile transitive package missed")

    commented = tomllib.loads('# pyo3 = "0.28"\nserde = "1"\n')
    expect(banned_in_manifest(commented) == [], "commented declaration flagged")

    underscored = tomllib.loads(
        """
        [dev_dependencies]
        pyo3 = "0.28"

        [build_dependencies]
        rustpython = "0.6"

        [target.'cfg(unix)'.build_dependencies]
        quickjs = "0.2"
        """
    )
    found_u = {pkg for _, _, pkg in banned_in_manifest(underscored)}
    expect("pyo3" in found_u, "underscored dev_dependencies missed")
    expect("rustpython" in found_u, "underscored build_dependencies missed")
    expect("quickjs" in found_u, "underscored target build_dependencies missed")

    if failures:
        print("dependency-scan self-test FAILED:", file=sys.stderr)
        for failure in failures:
            print(f"  {failure}", file=sys.stderr)
        return 1
    print("ok: dependency-scan self-test passed")
    return 0


def main(argv: list[str] | None = None) -> int:
    argv = sys.argv[1:] if argv is None else argv
    if "--self-test" in argv:
        if tomllib is None:
            print("self-test requires Python 3.11+ (tomllib)", file=sys.stderr)
            return 2
        return self_test()
    if tomllib is None:
        print(
            "remote-code absence gate requires Python 3.11+ (tomllib); "
            "CI uses the ubuntu-latest default interpreter",
            file=sys.stderr,
        )
        return 2
    files = tracked_files()
    problems = check_banned_deps(files) + check_trust_remote_code(files)
    if problems:
        print("remote-code absence gate FAILED (RT-MOD-007):", file=sys.stderr)
        for problem in problems:
            print(f"  {problem}", file=sys.stderr)
        return 1
    print("ok: no dynamic-runtime dependencies, no trust_remote_code surface")
    return 0


if __name__ == "__main__":
    sys.exit(main())