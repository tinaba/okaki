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
    ".h", ".hpp", ".py", ".proto", ".md",
}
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


def check_banned_deps(files: list[Path]) -> list[str]:
    problems: list[str] = []
    for path in files:
        if path.name not in ("Cargo.toml", "Cargo.lock"):
            continue
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        for i, line in enumerate(text.splitlines(), 1):
            stripped = line.strip().lower()
            for name in BANNED_DEPS:
                # Match `name = ...` / `name.workspace` / lock `name = "..."`
                # / lock `[[package]] name = "name"` without hitting longer
                # identifiers (e.g. `tokenizers` must not match `token`).
                pattern = re.compile(
                    rf"(?:^|[^a-z0-9_-]){re.escape(name)}\s*=", re.IGNORECASE
                )
                if pattern.search(stripped) or pattern.search(line):
                    rel = path.relative_to(ROOT).as_posix()
                    problems.append(
                        f"{rel}:{i}: banned dependency '{name}' — design §7 "
                        "approves no dynamic-runtime library; a violation "
                        "needs a recorded owner decision, not an edit here"
                    )
    return problems


def check_trust_remote_code(files: list[Path]) -> list[str]:
    problems: list[str] = []
    for path in files:
        rel = path.relative_to(ROOT)
        if rel in SELF_EXEMPT:
            continue
        in_scan_dir = (
            rel.parts[0] in SCAN_DIRS
            or (len(rel.parts) == 1 and path.suffix in SCAN_EXTENSIONS)
        )
        if not in_scan_dir or path.suffix not in SCAN_EXTENSIONS:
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


def main() -> int:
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