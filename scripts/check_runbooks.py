#!/usr/bin/env python3
"""Runbook link gate (development plan PR-005, design §14.2).

Enforces, and fails CI (exit 1) on:
  1. any `runbook:` in schema/errors.yaml pointing at a missing file, or a
     runbook that does not mention the code it serves;
  2. any runbook under docs/runbooks/ that nothing references (except
     README.md); operational-state runbooks are declared in the registry's
     `operational_runbooks` list;
  3. any `OKK-<COMPONENT>-*` code literal appearing in product code
     (crates/, apps/, engine/, proto/) that is absent from the registry — a
     fake or hand-added code cannot ship without a registry entry + runbook.
  4. the index (docs/runbooks/README.md): every runbook file (error-code and
     operational) linked, and every registered code mentioned — PR-089
     completes the library; a new code/runbook without an index row fails.

KB identifiers (`OKK-KB-NNNN`) are registry-sourced, not codes, and are
excluded. Negative tests may mark a file with a `runbook-gate: exempt`
comment; the literal is then not treated as a shipped code.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
REGISTRY = ROOT / "schema" / "errors.yaml"
RUNBOOKS = ROOT / "docs" / "runbooks"
# Full form OKK-COMPONENT-(NNNN|SYMBOLIC). The lookahead excludes KB ids
# (OKK-KB-NNNN), which are registry-sourced references, not error codes.
CODE_LITERAL = re.compile(r"\bOKK-(?!KB-)([A-Z]{2,4}-(?:\d{4}|[A-Z][A-Z0-9-]*))\b")
EXEMPT_MARK = "runbook-gate: exempt"
CODE_DIRS = ("crates", "apps", "engine", "proto")
SKIP = re.compile(r"/target/|/\.git/|descriptor-inventory")


def main() -> None:
    data = yaml.safe_load(REGISTRY.read_text(encoding="utf-8"))
    entries = data["errors"]
    registered = {e["code"] for e in entries}

    problems: list[str] = []

    # 1 + 2: registry <-> runbook file correspondence
    referenced: set[str] = {Path(p).name for p in data.get("operational_runbooks", [])}
    for e in entries:
        rb = ROOT / e["runbook"]
        if not rb.is_file():
            problems.append(f"{e['code']}: runbook missing: {e['runbook']}")
            continue
        referenced.add(rb.name)
        if e["code"] not in rb.read_text(encoding="utf-8"):
            problems.append(f"{e['code']}: runbook {e['runbook']} does not mention the code")
    for f in sorted(RUNBOOKS.glob("*.md")):
        if f.name != "README.md" and f.name not in referenced:
            problems.append(f"{f.relative_to(ROOT)}: orphaned runbook (nothing references it)")

    # 4: README index completeness (PR-089)
    index = RUNBOOKS / "README.md"
    if not index.is_file():
        problems.append("docs/runbooks/README.md: index missing")
    else:
        index_text = index.read_text(encoding="utf-8")
        for f in sorted(RUNBOOKS.glob("*.md")):
            if f.name != "README.md" and f"({f.name})" not in index_text:
                problems.append(f"docs/runbooks/README.md: index does not link {f.name}")
        for code in sorted(registered):
            if code not in index_text:
                problems.append(f"docs/runbooks/README.md: index does not mention {code}")

    # 3: every OKK-* literal in product code must be registered
    for d in CODE_DIRS:
        base = ROOT / d
        if not base.is_dir():
            continue
        for path in base.rglob("*"):
            if not path.is_file() or SKIP.search(str(path.relative_to(ROOT))):
                continue
            try:
                text = path.read_text(encoding="utf-8")
            except UnicodeDecodeError:
                continue
            for tail in set(CODE_LITERAL.findall(text)):
                code = f"OKK-{tail}"
                if code not in registered and EXEMPT_MARK not in text:
                    problems.append(f"{path.relative_to(ROOT)}: unregistered code {code}")

    if problems:
        sys.exit("runbook gate failed:\n  " + "\n  ".join(problems))
    print(f"ok: {len(registered)} codes, all runbooks linked, no unregistered code literals")


if __name__ == "__main__":
    main()
