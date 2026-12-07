#!/usr/bin/env python3
"""Documentation governance validator for the requirements specification.

Enforces the rules the specification imposes on itself (docs/requirements.md):

- DOC-001  every normative requirement has a unique, stable identifier
- DOC-004  no unresolved placeholders (TBD/TODO/FIXME) in normative text
- DOC-005  machine-readable export preserves requirement ID, priority,
           normative text, verification method, and acceptance trace
- 1.2      English is the only normative language
- 1.3      a P0 requirement shall not use "should" as its controlling verb
- 19/20    acceptance-scenario and verification-matrix table schema validation

Usage:
    python3 scripts/validate_requirements.py docs/requirements.md \
        --export build/requirements.json

Exit code is 1 when any error is found; warnings never fail the run.
"""

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

REQ_ID = re.compile(r"^[A-Z][A-Z0-9]*(?:-[A-Z][A-Z0-9]*)*-\d{3}$")
REQ_ID_IN_TEXT = re.compile(r"\b[A-Z][A-Z0-9]*(?:-[A-Z][A-Z0-9]*)*-\d{3}\b")
AC_ID = re.compile(r"^AC-\d{3}$")
PRIORITY = re.compile(r"^P[0-9]$")
PLACEHOLDER = re.compile(r"\b(TBD|TODO|FIXME)\b")
SHOULD = re.compile(r"\bshould\b", re.IGNORECASE)
# Scripts that indicate a non-English normative text (CJK, Hangul, Cyrillic,
# Hebrew, Arabic, fullwidth forms). Accented Latin characters are allowed.
NON_ENGLISH = re.compile(
    "[\u2E80-\u9FFF\uAC00-\uD7AF\u3040-\u30FF\u0400-\u04FF"
    "\u05D0-\u05FF\u0600-\u06FF\uFF00-\uFFEF]"
)
CODE_SPAN = re.compile(r"`[^`]*`")

REQ_HEADER = ["ID", "Priority", "Requirement"]
AC_HEADER = ["ID", "Scenario", "Pass condition", "Priority"]
MATRIX_HEADER = ["requirement family", "primary verification"]


def plain(text):
    """Remove inline code spans so literal mentions are not linted."""
    return CODE_SPAN.sub("", text)


def parse_tables(lines):
    """Return (section, line_no, header, rows) for every pipe table."""
    section = ""
    block = []  # (line_no, cells)
    tables = []
    for idx, line in enumerate(lines, start=1):
        if line.startswith("#"):
            section = line.lstrip("#").strip()
        if line.strip().startswith("|"):
            cells = [c.strip() for c in line.strip().strip("|").split("|")]
            block.append((idx, cells))
        else:
            if block:
                tables.append((section, block))
                block = []
    if block:
        tables.append((section, block))

    out = []
    for section, block in tables:
        first_line = block[0][0]
        header = [c.strip("` ").strip() for c in block[0][1]]
        rows = block[1:]
        if rows and all(re.fullmatch(r":?-+:?", c) for c in rows[0][1]):
            rows = rows[1:]
        out.append((section, first_line, header, rows))
    return out


def git_revision():
    try:
        # Pinned for the same reason as scripts/gen_errors.py: text=True alone
        # would decode through the console locale. This output is ASCII-only
        # today, so it is not a demonstrated defect, but the pattern is the one
        # that broke the codegen gate on a non-UTF-8 Windows locale.
        return subprocess.check_output(
            ["git", "rev-parse", "HEAD"],
            stderr=subprocess.DEVNULL, text=True, encoding="utf-8",
        ).strip()
    except Exception:
        return "unknown"


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("files", nargs="+", help="requirements markdown files")
    parser.add_argument("--export", help="write the DOC-005 JSON export here")
    parser.add_argument("--quiet", action="store_true", help="only print errors")
    args = parser.parse_args()

    errors = []
    warnings = []
    requirements = []          # insertion-ordered DOC-005 records
    seen_ids = {}              # DOC-001 uniqueness across all files
    acceptance = []            # AC scenario records
    ac_texts = {}              # AC id -> combined text for trace search
    verification_map = {}      # family -> primary verification
    unmapped_families = set()

    for file in args.files:
        path = Path(file)
        try:
            text = path.read_text(encoding="utf-8")
        except OSError as exc:
            errors.append(f"{path}: cannot read: {exc}")
            continue

        lines = text.splitlines()

        # Section 1.2: English-only normative language.
        for idx, line in enumerate(lines, start=1):
            bad = sorted(set(NON_ENGLISH.findall(line)))
            if bad:
                errors.append(
                    f"{path}:{idx}: non-English text in normative document "
                    f"(section 1.2): {bad!r}"
                )

        for section, first_line, header, rows in parse_tables(lines):
            norm = [c.lower() for c in header]

            if header == REQ_HEADER:
                if len(header) != 3:
                    errors.append(
                        f"{path}:{first_line}: requirement table must have "
                        f"exactly columns ID | Priority | Requirement"
                    )
                for lineno, cells in rows:
                    if len(cells) != 3:
                        errors.append(
                            f"{path}:{lineno}: requirement row has "
                            f"{len(cells)} cells, expected 3"
                        )
                        continue
                    rid, priority, body = cells
                    if not REQ_ID.match(rid):
                        errors.append(
                            f"{path}:{lineno}: '{rid}' is not a valid "
                            f"requirement ID (DOC-001)"
                        )
                        continue
                    if rid in seen_ids:
                        errors.append(
                            f"{path}:{lineno}: duplicate requirement ID "
                            f"'{rid}' already used at {seen_ids[rid]} "
                            f"(DOC-001)"
                        )
                    seen_ids[rid] = f"{path}:{lineno}"
                    if not PRIORITY.match(priority):
                        errors.append(
                            f"{path}:{lineno}: '{priority}' is not a valid "
                            f"priority class (P0/P1/P2) for {rid}"
                        )
                    if not body:
                        errors.append(
                            f"{path}:{lineno}: empty normative text for {rid}"
                        )
                        continue
                    body_plain = plain(body)
                    if priority == "P0" and SHOULD.search(body_plain):
                        errors.append(
                            f"{path}:{lineno}: P0 requirement {rid} uses "
                            f"'should' as a controlling verb (section 1.3)"
                        )
                    ph = PLACEHOLDER.search(body_plain)
                    if ph:
                        errors.append(
                            f"{path}:{lineno}: unresolved placeholder "
                            f"'{ph.group(0)}' in {rid} (DOC-004)"
                        )
                    family = re.sub(r"-\d{3}$", "", rid)
                    requirements.append(
                        {
                            "requirement_id": rid,
                            "priority": priority,
                            "normative_text": body,
                            "family": family,
                            "section": section,
                            "source_file": str(path),
                            "source_line": lineno,
                        }
                    )

            elif header == AC_HEADER:
                for lineno, cells in rows:
                    if len(cells) != 4:
                        errors.append(
                            f"{path}:{lineno}: acceptance row has "
                            f"{len(cells)} cells, expected 4 "
                            f"(ID | Scenario | Pass condition | Priority)"
                        )
                        continue
                    aid, scenario, condition, priority = cells
                    if not AC_ID.match(aid):
                        errors.append(
                            f"{path}:{lineno}: '{aid}' is not a valid "
                            f"acceptance scenario ID (AC-NNN)"
                        )
                        continue
                    if aid in seen_ids:
                        errors.append(
                            f"{path}:{lineno}: duplicate acceptance ID "
                            f"'{aid}' already used at {seen_ids[aid]}"
                        )
                    seen_ids[aid] = f"{path}:{lineno}"
                    if not PRIORITY.match(priority):
                        errors.append(
                            f"{path}:{lineno}: '{priority}' is not a valid "
                            f"priority class for {aid}"
                        )
                    if not scenario or not condition:
                        errors.append(
                            f"{path}:{lineno}: acceptance scenario {aid} is "
                            f"missing its scenario or pass condition"
                        )
                    acceptance.append(
                        {
                            "scenario_id": aid,
                            "scenario": scenario,
                            "pass_condition": condition,
                            "priority": priority,
                        }
                    )
                    ac_texts[aid] = plain(scenario + " " + condition)

            elif norm == MATRIX_HEADER:
                for lineno, cells in rows:
                    if len(cells) != 2:
                        errors.append(
                            f"{path}:{lineno}: verification-matrix row has "
                            f"{len(cells)} cells, expected 2"
                        )
                        continue
                    families, method = cells[0], cells[1]
                    for fam in families.split(","):
                        fam = fam.strip().strip("`").strip()
                        fam = re.sub(r"-\*$", "", fam)
                        if fam:
                            verification_map[fam] = method
            # Other tables are informational; not schema-checked.

    # Build the DOC-005 export records.
    def verification_for(family):
        best = None
        for fam, method in verification_map.items():
            if family == fam or family.startswith(fam + "-"):
                if best is None or len(fam) > len(best[0]):
                    best = (fam, method)
        return best[1] if best else None

    for req in requirements:
        method = verification_for(req["family"])
        if method is None:
            unmapped_families.add(req["family"])
        trace = sorted(
            aid for aid, txt in ac_texts.items()
            if req["requirement_id"] in txt
        )
        req["verification_method"] = method
        req["acceptance_trace"] = trace

    for fam in sorted(unmapped_families):
        warnings.append(
            f"requirement family '{fam}' has no row in the verification "
            f"matrix (section 20); export sets verification_method to null"
        )

    untraced = sum(1 for r in requirements if not r["acceptance_trace"])
    if acceptance and untraced:
        warnings.append(
            f"{untraced}/{len(requirements)} requirements are not referenced "
            f"by any acceptance scenario text; acceptance_trace is empty"
        )

    export = {
        "schema_version": "1.0",
        "generated_by": "scripts/validate_requirements.py",
        "source_files": [str(Path(f)) for f in args.files],
        "source_revision": git_revision(),
        "requirements": requirements,
        "acceptance_scenarios": acceptance,
        "warnings": warnings,
    }
    if args.export:
        out = Path(args.export)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(
            json.dumps(export, indent=2, ensure_ascii=False) + "\n",
            encoding="utf-8",
        )

    if not args.quiet:
        print(f"requirements checked: {len(requirements)}")
        print(f"acceptance scenarios: {len(acceptance)}")
        print(f"verification-matrix families: {len(verification_map)}")
    for w in warnings:
        print(f"::warning::{w}")
    for e in errors:
        print(f"::error::{e}")
    print(f"errors: {len(errors)}, warnings: {len(warnings)}")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
