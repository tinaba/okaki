#!/usr/bin/env python3
"""Conformance vector harness (PR-025a; REF-008, A-5, design §14.2).

REF-008 requires an algorithm implementation to define independent correctness
tests, and A-5 restricts the conformance corpus to public specifications and
license-verified community vectors. This harness is what both hang on: it
loads the vector files under `vectors/`, proves each is well formed and
licensed, and runs it against the suite it names. The vector file format is
documented in `tests/conformance/README.md`.

The harness is deliberately skeleton-only. It validates and routes vectors;
it does not implement GGUF, tokenizer, template, or API behaviour. A vector
naming a suite with no registered implementation is an error, never a skip:
a vector that did not run but reports as passing is worse than no vector at
all (fail closed, design §9).

Fail-closed rules:

  - a missing or empty `vectors/` directory is an error, so the CI job cannot
    go green by having nothing to run
  - a vector file that does not parse, that repeats a mapping key, or that
    carries a field the runner does not know, is an error
  - a vector without provenance, licence, or reference record is an error
    (A-5: no unlicensed or unattributed vector may gate a component)
  - a licence outside the allowlist is an error
  - a vector id repeated across the corpus is an error
  - a negative vector without a code registered in `schema/errors.yaml` is
    an error

Usage:
    python3 tests/conformance/run_conformance.py [--self-test] [--root DIR]

Exit code 0 = every vector ran and matched; 1 = a vector failed, the corpus
is unusable, or one of the rules above fired.
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from typing import Any, NamedTuple

try:
    import yaml
    from yaml.constructor import ConstructorError
except ImportError:  # pragma: no cover
    print("error: pyyaml is required (pip install pyyaml)", file=sys.stderr)
    sys.exit(2)

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SCRIPT = os.path.abspath(__file__)

SCHEMA_VERSION = 1

# Suites the corpus may name. Only the ones in IMPLEMENTED can run; the rest
# name the PR that will register them, so an unrun vector fails loudly with a
# follow-up a contributor can point at.
SUITES = {
    "selftest": "harness self-test (PR-025a)",
    "gguf": "GGUF loader vectors (PR-023b-2)",
    "tokenizer": "tokenizer vectors (PR-025b)",
    "template": "chat-template subset vectors (PR-026b)",
    "api": "API profile conformance vectors (M7)",
}
IMPLEMENTED = {"selftest"}

# Kept in step with the dependency allowlist in deny.toml, which covers crates
# rather than vectors: widening either is a policy decision that needs a
# licence note in docs/references/, not a convenience edit here (A-5).
LICENCE_ALLOWLIST = {
    "MIT",
    "Apache-2.0",
    "Apache-2.0 WITH LLVM-exception",
    "BSD-3-Clause",
    "ISC",
    "Unicode-DFS-2016",
    "Unicode-3.0",
    "Zlib",
}

# Every reason the validator can emit. The self-test corpus asserts against
# these tokens, so a new rule without a token here is a harness defect.
KNOWN_REASONS = frozenset({
    "unparseable",
    "empty-vector-directory",
    "unknown-field",
    "bad-schema-version",
    "missing-provenance",
    "missing-source",
    "missing-licence",
    "unlicensed",
    "missing-reference-record",
    "unknown-reference-record",
    "unknown-suite",
    "empty-vector-set",
    "missing-id",
    "duplicate-id",
    "missing-description",
    "missing-input",
    "missing-expect",
    "missing-verdict",
    "unknown-verdict",
    "missing-reason",
    "unknown-reason",
    "missing-ok",
    "missing-error-code",
    "unregistered-code",
})

TOP_LEVEL_FIELDS = ("schema_version", "suite", "provenance", "vectors")
PROVENANCE_FIELDS = ("source", "licence", "reference_record")
PROVENANCE_REASON = {
    "source": "missing-source",
    "licence": "missing-licence",
    "reference_record": "missing-reference-record",
}
VECTOR_FIELDS = ("id", "description", "input", "expect")
EXPECT_FIELDS = {
    "selftest": ("verdict", "reason"),
    "default": ("ok", "code"),
}
VERDICTS = ("accept", "reject")

CODE_RE = re.compile(r"^OKK-[A-Z0-9-]+$")


class Finding(NamedTuple):
    reason: str
    detail: str


class VectorFailure(NamedTuple):
    vector_id: str
    detail: str


# --- validation -------------------------------------------------------------


class StrictSafeLoader(yaml.SafeLoader):
    """SafeLoader that refuses a mapping repeating a key.

    PyYAML's default keeps the *last* of two identical keys, so a vector that
    declares `verdict: reject` and then `verdict: accept` carries only the
    second one and the first assertion never reaches the runner. A conformance
    corpus has to be exact about what it asserts, so the repeat is refused at
    parse time instead of quietly overwriting a check. Every document the
    harness reads goes through this loader.

    The merge key is not a key. `<<` names a mapping to inherit, the merge tag
    has no scalar constructor, and constructing it would fail with "could not
    determine a constructor for the tag 'tag:yaml.org,2002:merge'" on a
    document the standard safe loader reads. Such a pair is skipped here and
    left to `SafeConstructor.construct_mapping`, which expands it first. The
    mapping's own keys are still checked, so a field it declares itself is not
    mistaken for a repeat of what it inherits.
    """

    def construct_mapping(self, node: Any, deep: bool = False) -> dict:
        seen: set = set()
        for key_node, _value_node in node.value:
            if key_node.tag == "tag:yaml.org,2002:merge":
                continue
            key = self.construct_object(key_node, deep=deep)
            if key in seen:
                raise ConstructorError(
                    "while constructing a mapping", node.start_mark,
                    f"found duplicate key {key!r}", key_node.start_mark,
                )
            seen.add(key)
        return super().construct_mapping(node, deep=deep)


def load_yaml(handle: Any) -> Any:
    """Parse one document, refusing duplicate keys."""
    return yaml.load(handle, Loader=StrictSafeLoader)


def registered_codes(root: str) -> set[str]:
    """Every code in the error registry, read rather than duplicated."""
    path = os.path.join(root, "schema", "errors.yaml")
    try:
        with open(path, encoding="utf-8") as handle:
            document = load_yaml(handle)
    except (OSError, yaml.YAMLError) as error:
        raise SystemExit(f"error: cannot read the error registry at {path}: {error}")
    return {entry["code"] for entry in document.get("errors", [])}


def check_provenance(provenance: Any, root: str) -> list[Finding]:
    if not isinstance(provenance, dict):
        return [Finding("missing-provenance", "provenance is missing or is not a mapping")]
    findings: list[Finding] = []
    # Checked before the required fields: `licence` misspelled as `license`
    # would otherwise read as a missing licence *and* leave the misspelled
    # value unexamined, so a reader sees one symptom for two mistakes.
    unknown = sorted(set(provenance) - set(PROVENANCE_FIELDS), key=repr)
    if unknown:
        findings.append(Finding("unknown-field", f"unknown provenance field(s) {unknown}"))
    for field in PROVENANCE_FIELDS:
        value = provenance.get(field)
        if not isinstance(value, str) or not value.strip():
            findings.append(Finding(PROVENANCE_REASON[field], f"provenance.{field} is missing or empty"))
    licence = provenance.get("licence")
    if isinstance(licence, str) and licence.strip() and licence not in LICENCE_ALLOWLIST:
        findings.append(Finding("unlicensed", f"licence '{licence}' is not in the allowlist"))
    record = provenance.get("reference_record")
    if isinstance(record, str) and record.strip() and record != "selftest":
        if not os.path.isfile(os.path.join(root, "docs", "references", f"{record}.md")):
            findings.append(Finding("unknown-reference-record", f"no docs/references/{record}.md"))
    return findings


def check_vector(
    entry: Any,
    suite: Any,
    seen: dict[str, str],
    codes: set[str],
    where: str,
) -> list[Finding]:
    if not isinstance(entry, dict):
        return [Finding("missing-id", f"{where}: vector is not a mapping")]
    unknown = sorted(set(entry) - set(VECTOR_FIELDS))
    if unknown:
        return [Finding("unknown-field", f"{where}: unknown vector field(s) {unknown}")]

    vector_id = entry.get("id")
    if not isinstance(vector_id, str) or not vector_id.strip():
        return [Finding("missing-id", f"{where}: vector has no id")]
    if vector_id in seen:
        return [Finding("duplicate-id", f"{where}: id '{vector_id}' already used by {seen[vector_id]}")]
    seen[vector_id] = where

    findings: list[Finding] = []
    description = entry.get("description")
    if not isinstance(description, str) or not description.strip():
        findings.append(Finding("missing-description", f"{vector_id}: no description"))
    if "input" not in entry:
        findings.append(Finding("missing-input", f"{vector_id}: no input"))
    expect = entry.get("expect")
    if expect is None:
        return findings + [Finding("missing-expect", f"{vector_id}: no expect")]
    if not isinstance(expect, dict):
        return findings + [Finding("missing-expect", f"{vector_id}: expect is not a mapping")]

    allowed = EXPECT_FIELDS.get(suite, EXPECT_FIELDS["default"])
    unknown = sorted(set(expect) - set(allowed))
    if unknown:
        findings.append(Finding("unknown-field", f"{vector_id}: unknown expect field(s) {unknown}"))

    if suite == "selftest":
        verdict = expect.get("verdict")
        if verdict is None:
            findings.append(Finding("missing-verdict", f"{vector_id}: no verdict"))
        elif verdict not in VERDICTS:
            findings.append(Finding("unknown-verdict", f"{vector_id}: verdict must be one of {VERDICTS}"))
        reason = expect.get("reason")
        if verdict == "reject" and not isinstance(reason, str):
            findings.append(Finding("missing-reason", f"{vector_id}: a rejection names no reason"))
        elif isinstance(reason, str) and reason not in KNOWN_REASONS:
            findings.append(Finding("unknown-reason", f"{vector_id}: unknown reason '{reason}'"))
        return findings

    ok = expect.get("ok")
    if not isinstance(ok, bool):
        findings.append(Finding("missing-ok", f"{vector_id}: expect.ok is not a boolean"))
    if ok is False:
        code = expect.get("code")
        if not isinstance(code, str) or not code.strip():
            findings.append(Finding("missing-error-code", f"{vector_id}: a negative vector names no code"))
        elif not CODE_RE.match(code) or code not in codes:
            findings.append(Finding("unregistered-code", f"{vector_id}: '{code}' is not registered"))
    return findings


def check_document(document: Any, where: str, seen: dict[str, str], root: str) -> list[Finding]:
    """Validate one vector file, or one self-test fragment: the same rules."""
    if not isinstance(document, dict):
        return [Finding("unparseable", f"{where}: document is not a mapping")]

    findings: list[Finding] = []
    unknown = sorted(set(document) - set(TOP_LEVEL_FIELDS))
    if unknown:
        findings.append(Finding("unknown-field", f"{where}: unknown field(s) {unknown}"))

    if document.get("schema_version") != SCHEMA_VERSION:
        findings.append(Finding(
            "bad-schema-version", f"{where}: schema_version must be {SCHEMA_VERSION}",
        ))

    suite = document.get("suite")
    if suite not in SUITES:
        findings.append(Finding("unknown-suite", f"{where}: suite '{suite}' is not known"))

    findings.extend(check_provenance(document.get("provenance"), root))

    vectors = document.get("vectors")
    if not isinstance(vectors, list) or not vectors:
        return findings + [Finding("empty-vector-set", f"{where}: vectors is missing or empty")]

    codes = registered_codes(root)
    for entry in vectors:
        findings.extend(check_vector(entry, suite, seen, codes, where))
    return findings


# --- execution --------------------------------------------------------------


def run_selftest(fragment: Any, root: str) -> tuple[str, list[str]]:
    """The only implemented suite: does the validator reach the documented verdict?

    The harness testing itself is the point of landing it before any
    implementation: the rules above are the contract PR-023b-2, PR-025b, and
    PR-026b will be measured against, and this is what proves they fire.
    """
    findings = check_document(fragment, "<fragment>", {}, root)
    return ("reject" if findings else "accept"), [finding.reason for finding in findings]


def load_corpus(root: str) -> tuple[list[tuple[str, Any]], list[Finding]]:
    vector_dir = os.path.join(root, "tests", "conformance", "vectors")
    if not os.path.isdir(vector_dir):
        return [], [Finding("empty-vector-directory", f"{vector_dir} does not exist")]
    names = sorted(name for name in os.listdir(vector_dir) if name.endswith((".yaml", ".yml")))
    if not names:
        return [], [Finding("empty-vector-directory", f"{vector_dir} holds no vector file")]

    documents: list[tuple[str, Any]] = []
    findings: list[Finding] = []
    for name in names:
        try:
            with open(os.path.join(vector_dir, name), encoding="utf-8") as handle:
                documents.append((name, load_yaml(handle)))
        except yaml.YAMLError as error:
            findings.append(Finding("unparseable", f"{name}: {error}"))
    return documents, findings


def harness_selftest(root: str) -> int:
    """Prove the runner refuses a corpus it cannot trust, and accepts one it can.

    The vector-file self-test covers document-level rules. These cover the ones
    a vector fragment cannot express: a corpus that is not there at all, a file
    that is not valid YAML, and a file whose YAML is valid but whose repeated
    key would silently drop an assertion. The accepted case is the mirror image
    and guards the other direction - a loader written to be strict about a
    corpus must still read the YAML the corpus is written in.
    """
    failures = 0
    with tempfile.TemporaryDirectory() as tmp:
        cases = {
            "an absent vector directory": None,
            "an unparseable vector file": "schema_version: 1\n  suite: selftest\n",
            # Valid YAML, and `reject` is what the runner would keep without a
            # strict loader. It must be refused, not read as an accept.
            "a vector file with a repeated key": (
                "schema_version: 1\n"
                "suite: selftest\n"
                "provenance:\n"
                "  source: okaki\n"
                "  licence: MIT\n"
                "  reference_record: selftest\n"
                "vectors:\n"
                "  - id: repeated\n"
                "    description: a verdict declared twice\n"
                "    input: {}\n"
                "    expect:\n"
                "      verdict: reject\n"
                "      verdict: accept\n"
            ),
        }
        for label, body in cases.items():
            corpus = os.path.join(tmp, "corpus", "tests", "conformance")
            if body is not None:
                os.makedirs(os.path.join(corpus, "vectors"), exist_ok=True)
                with open(os.path.join(corpus, "vectors", "broken.yaml"), "w", encoding="utf-8") as handle:
                    handle.write(body)
            code = subprocess.call(
                [sys.executable, SCRIPT, "--root", corpus],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            )
            if code == 0:
                print(f"FAIL self-test: {label} exited 0", file=sys.stderr)
                failures += 1

        # A corpus that inherits a vector through a `<<` merge has to run. The
        # second vector declares no `input` or `expect` of its own; the merge
        # key is not a repeat of them, and refusing it would reject valid YAML.
        accepted = os.path.join(tmp, "accepted")
        os.makedirs(os.path.join(accepted, "tests", "conformance", "vectors"), exist_ok=True)
        # The synthetic root has no error registry, and validation always reads
        # one, so it borrows the shipped registry.
        os.makedirs(os.path.join(accepted, "schema"), exist_ok=True)
        shutil.copyfile(
            os.path.join(REPO, "schema", "errors.yaml"),
            os.path.join(accepted, "schema", "errors.yaml"),
        )
        with open(
            os.path.join(accepted, "tests", "conformance", "vectors", "merged.yaml"),
            "w", encoding="utf-8",
        ) as handle:
            handle.write(
                "schema_version: 1\n"
                "suite: selftest\n"
                "provenance:\n"
                "  source: okaki\n"
                "  licence: MIT\n"
                "  reference_record: selftest\n"
                "vectors:\n"
                "  - &base\n"
                "    id: merge-source\n"
                "    description: the vector the next one inherits from\n"
                "    input: {}\n"
                "    expect:\n"
                "      verdict: reject\n"
                "      reason: bad-schema-version\n"
                "  - <<: *base\n"
                "    id: merge-inheritor\n"
            )
        code = subprocess.call(
            [sys.executable, SCRIPT, "--root", accepted],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        if code != 0:
            print("FAIL self-test: a corpus inheriting a vector through a merge key "
                  "did not run", file=sys.stderr)
            failures += 1
    if failures:
        return failures
    print("ok: harness self-test - unusable corpora are rejected, merge-key corpora are not")
    return 0


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="Run the okaki conformance vector corpus.")
    parser.add_argument("--self-test", action="store_true",
                        help="also exercise the harness on corpora it must refuse")
    parser.add_argument("--root", default=REPO, help="repository root to validate against")
    args = parser.parse_args(argv)
    root = args.root

    documents, findings = load_corpus(root)
    seen: dict[str, str] = {}
    for name, document in documents:
        findings.extend(check_document(document, name, seen, root))

    failures: list[VectorFailure] = []
    ran = 0
    # Execution is gated on the corpus being trustworthy: an unusable corpus
    # reports its findings and stops rather than running a subset of it.
    if not findings:
        for name, document in documents:
            suite = document.get("suite") if isinstance(document, dict) else None
            if suite not in IMPLEMENTED:
                print(f"error: {name}: suite '{suite}' has no implementation "
                      f"({SUITES.get(suite, 'unknown suite')})", file=sys.stderr)
                return 1
            for entry in document.get("vectors", []):
                expect = entry.get("expect", {}) if isinstance(entry, dict) else {}
                verdict, reasons = run_selftest(entry.get("input"), root)
                ran += 1
                if verdict != expect.get("verdict") or (
                    isinstance(expect.get("reason"), str) and expect["reason"] not in reasons
                ):
                    failures.append(VectorFailure(
                        entry.get("id", "<no id>"),
                        f"expected verdict '{expect.get('verdict')}' with reason "
                        f"'{expect.get('reason')}', got '{verdict}' with reasons {reasons}",
                    ))

    for finding in findings:
        print(f"REJECTED {finding.reason}: {finding.detail}", file=sys.stderr)
    for failure in failures:
        print(f"FAIL {failure.vector_id}: {failure.detail}", file=sys.stderr)
    if findings or failures:
        return 1
    if args.self_test:
        return harness_selftest(root)
    print(f"ok: {ran} conformance vector(s) ran, all matched")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))