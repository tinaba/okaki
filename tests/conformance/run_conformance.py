#!/usr/bin/env python3
"""Conformance vector harness (PR-025a; REF-008, A-5, design §14.2).

REF-008 requires an algorithm implementation to define independent correctness
tests, and A-5 restricts the conformance corpus to public specifications and
license-verified community vectors. This harness is what both hang on: it
loads the vector files under `vectors/`, proves each is well formed and
licensed, and runs it against the suite it names. The vector file format is
documented in `tests/conformance/README.md`.

The `gguf` and `template` suites execute through the C++ conformance runner
(`okaki_conformance_runner`, built from `engine/core/tests/conformance_runner.cpp`):
the vectors are specified against the public format specifications, and the
only implementation allowed to answer them is the engine's own, driven one
input at a time over the file protocol the runner documents. The tokenizer and
API suites still have no registered implementation; a vector naming a suite
with none is an error, never a skip: a vector that did not run but reports as
passing is worse than no vector at all (fail closed, design §9).

Fail-closed rules:

  - a missing or empty `vectors/` directory is an error, so the CI job cannot
    go green by having nothing to run
  - a vector file that does not parse, that repeats a mapping key or a merge
    key, or that carries a field the runner does not know, is an error
  - a vector without provenance, licence, or reference record is an error
    (A-5: no unlicensed or unattributed vector may gate a component)
  - a licence outside the allowlist is an error
  - a vector id repeated across the corpus is an error
  - a negative vector without a code registered in `schema/errors.yaml` is
    an error
  - an engine-backed suite whose runner binary cannot be found or cannot run
    an input is an error, never a skip

Usage:
    python3 tests/conformance/run_conformance.py [--self-test] [--root DIR]

Exit code 0 = every vector ran and matched; 1 = a vector failed, the corpus
is unusable, or one of the rules above fired.
"""
from __future__ import annotations

import argparse
import json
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
IMPLEMENTED = {"selftest", "gguf", "template"}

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
    "bad-output",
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
    # `output` pins the rendered bytes of a `template` vector; only the
    # engine-backed template suite may assert one.
    "template": ("ok", "code", "output"),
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


MERGE_TAG = "tag:yaml.org,2002:merge"
VALUE_TAG = "tag:yaml.org,2002:value"
STR_TAG = "tag:yaml.org,2002:str"


class StrictSafeLoader(yaml.SafeLoader):
    """SafeLoader that refuses a mapping repeating a key.

    PyYAML's default keeps the *last* of two identical keys, so a vector that
    declares `verdict: reject` and then `verdict: accept` carries only the
    second one and the first assertion never reaches the runner. A conformance
    corpus has to be exact about what it asserts, so the repeat is refused at
    parse time instead of quietly overwriting a check. Every document the
    harness reads goes through this loader.

    The check runs over each mapping in its **original** form, and over each
    node exactly once. `SafeConstructor.flatten_mapping` splices a merge
    source's pairs into the mapping that merges it, in place, so a source that
    is merged somewhere else ends up holding inherited keys beside the ones it
    declares; scanning it again would read an override as a repeat and reject a
    corpus written correctly. Checking before the splice happens, and keeping
    every node already checked, separates the two:

      - a mapping that declares one key twice is refused, and so is a repeat
        hidden inside a mapping a `<<` reaches, which would drop an assertion
        the same way;
      - a mapping merged into two places, or merged and then aliased directly,
        is refused nowhere, because it declares nothing twice;
      - a second `<<` on one mapping is refused: PyYAML expands the merge keys
        in order and the last source wins, so a repeated merge would settle a
        verdict out of sight.

    Checking before the splice also means checking keys PyYAML has not finished
    resolving, so a plain `=` key - which resolves to the value tag, a tag with
    no constructor of its own - is retagged to a string here the same way
    `flatten_mapping` retags it there. Two spellings of the same key then
    compare equal, which is what makes `=: 1` beside `"=": 2` a duplicate.

    Several sources under a single `<<` stay allowed; that is the documented
    way to inherit from more than one mapping.
    """

    def __init__(self, *args: Any, **kwargs: Any) -> None:
        super().__init__(*args, **kwargs)
        # Nodes, not their `id()`s: splicing a merge source drops the last
        # reference to it, and a recycled address would then read as a node
        # that has already been checked and skip it.
        self.checked: set = set()

    def construct_mapping(self, node: Any, deep: bool = False) -> dict:
        self.check_declared(node, deep=deep)
        return super().construct_mapping(node, deep=deep)

    def check_declared(self, node: Any, deep: bool) -> None:
        """Refuse a repeated key or a second merge key in what a mapping declares."""
        if node in self.checked:
            return
        self.checked.add(node)
        seen: set = set()
        merged = False
        for key_node, value_node in node.value:
            if key_node.tag == MERGE_TAG:
                if merged:
                    raise ConstructorError(
                        "while constructing a mapping", node.start_mark,
                        "found a second merge key", key_node.start_mark,
                    )
                merged = True
                self.check_merge_source(value_node, deep=deep)
                continue
            if key_node.tag == VALUE_TAG:
                # A plain `=` key resolves to YAML's value tag, which has no
                # constructor of its own; `SafeConstructor.flatten_mapping`
                # retags it to a string while it splices. This check runs
                # first, so it retags too. Without that a corpus carrying an
                # unquoted `=` key is refused for a tag it cannot construct,
                # and an unquoted `=` beside a quoted `"="` reads as two keys
                # instead of the duplicate it is.
                key_node.tag = STR_TAG
            key = self.construct_object(key_node, deep=deep)
            if key in seen:
                raise ConstructorError(
                    "while constructing a mapping", node.start_mark,
                    f"found duplicate key {key!r}", key_node.start_mark,
                )
            seen.add(key)

    def check_merge_source(self, value_node: Any, deep: bool) -> None:
        """Check what a `<<` reaches, so a merge cannot hide a repeated key."""
        if isinstance(value_node, yaml.SequenceNode):
            sources: list = list(value_node.value)
        else:
            sources = [value_node]
        for source in sources:
            if not isinstance(source, yaml.MappingNode):
                raise ConstructorError(
                    "while constructing a mapping", value_node.start_mark,
                    "expected a mapping for merging", source.start_mark,
                )
            self.check_declared(source, deep=deep)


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
    if suite == "template":
        # A pinned output is only meaningful for a rendered vector, and a
        # rendered vector needs the context to render with; a positive vector
        # without `output` merely asserts the template is accepted.
        if "output" in expect:
            # A pinned output on a rejected vector would never be checked: the
            # runner writes no render payload when the status is not kOk, so
            # asserting one would silently pass on an error code alone.
            if ok is False:
                findings.append(Finding(
                    "bad-output",
                    f"{vector_id}: expect.output requires expect.ok to be true",
                ))
            if not isinstance(expect["output"], str):
                findings.append(Finding("bad-output", f"{vector_id}: expect.output is not a string"))
            vector_input = entry.get("input")
            if not isinstance(vector_input, dict) or "context" not in vector_input:
                findings.append(Finding(
                    "missing-input",
                    f"{vector_id}: expect.output needs a render, so input needs a context",
                ))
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


# --- engine-backed suites ------------------------------------------------------

# A vector whose input the runner binary answers. The suites share one binary
# and one status-token protocol (see engine/core/tests/conformance_runner.cpp
# and tests/conformance/README.md); the suite only decides how the vector's
# `input` becomes command-line files and which subcommand runs.
ENGINE_SUITES = ("gguf", "template")
RUNNER_TIMEOUT_SECONDS = 60


def locate_runner(root: str) -> str | None:
    """The C++ conformance runner, or None when nothing usable is at hand.

    `OKAKI_CONFORMANCE_RUNNER` wins when set - even when it points nowhere,
    which is an error rather than a fallback, so a CI job that exports a wrong
    path cannot silently drift to a stale local build. Otherwise the default
    build directories of this checkout are probed.
    """
    override = os.environ.get("OKAKI_CONFORMANCE_RUNNER")
    if override is not None:
        return override if os.path.isfile(override) else None
    names = ("okaki_conformance_runner", "okaki_conformance_runner.exe")
    bases = ("build", "build-engine", "build-cfsmoke")
    layouts = (
        ("core",),
        ("core", "Release"),
        ("core", "Debug"),
    )
    for base in bases:
        for layout in layouts:
            for name in names:
                candidate = os.path.join(root, base, *layout, name)
                if os.path.isfile(candidate):
                    return candidate
    return None


def engine_vector_command(suite: str, vector_input: dict, workdir: str) -> tuple[list[str], str] | VectorFailure:
    """Materialise one vector's input as runner files; return (argv, label).

    A vector the adapter cannot even prepare is a failure of the vector, not
    of the runner: the corpus is wrong, and saying so here keeps the runner's
    exit code meaning only what the runner decided.
    """
    vector_id = str(vector_input.get("__id", "<no id>"))
    if suite == "gguf":
        hex_digits = vector_input.get("bytes")
        if not isinstance(hex_digits, str):
            return VectorFailure(vector_id, "input.bytes is missing or is not a string")
        try:
            data = bytes.fromhex(hex_digits)
        except ValueError as error:
            return VectorFailure(vector_id, f"input.bytes is not valid hex: {error}")
        if not data:
            return VectorFailure(vector_id, "input.bytes is empty")
        path = os.path.join(workdir, "input.gguf")
        with open(path, "wb") as handle:
            handle.write(data)
        return ["gguf", path], "gguf"

    template = vector_input.get("template")
    if not isinstance(template, str):
        return VectorFailure(vector_id, "input.template is missing or is not a string")
    path = os.path.join(workdir, "template.txt")
    with open(path, "w", encoding="utf-8", newline="") as handle:
        handle.write(template)
    if "context" not in vector_input:
        return ["template-parse", path], "template-parse"
    context_path = os.path.join(workdir, "context.json")
    with open(context_path, "w", encoding="utf-8") as handle:
        json.dump(vector_input["context"], handle, ensure_ascii=False)
    return ["template-render", path, context_path], "template-render"


def run_engine_vector(binary: str, suite: str, entry: Any) -> VectorFailure | None:
    """Run one gguf/template vector against the runner; None means it matched."""
    if not isinstance(entry, dict):
        return VectorFailure("<no id>", "vector is not a mapping")
    vector_id = str(entry.get("id", "<no id>"))
    expect = entry.get("expect")
    vector_input = entry.get("input")
    if not isinstance(expect, dict) or not isinstance(vector_input, dict):
        return VectorFailure(vector_id, "vector is missing its input or expect mapping")
    labeled = {"__id": vector_id, **vector_input}
    with tempfile.TemporaryDirectory(prefix="okaki-cf-") as workdir:
        prepared = engine_vector_command(suite, labeled, workdir)
        if isinstance(prepared, VectorFailure):
            return prepared
        argv, label = prepared
        try:
            completed = subprocess.run(
                [binary, *argv], capture_output=True, timeout=RUNNER_TIMEOUT_SECONDS,
            )
        except subprocess.TimeoutExpired:
            return VectorFailure(vector_id, f"the runner did not answer '{label}' within "
                                           f"{RUNNER_TIMEOUT_SECONDS}s")
        except OSError as error:
            return VectorFailure(vector_id, f"cannot execute the runner binary: {error}")
    if completed.returncode != 0:
        detail = completed.stderr.decode("utf-8", errors="replace").strip()
        return VectorFailure(vector_id, f"the runner could not run '{label}' "
                                        f"(exit {completed.returncode}): {detail}")
    token_line, _, payload = completed.stdout.partition(b"\n")
    token = token_line.decode("utf-8", errors="replace").strip()
    expected_ok = expect.get("ok")
    if expected_ok is True:
        if token != "OK":
            return VectorFailure(vector_id, f"expected status OK, the runner said '{token}'")
        if "output" in expect:
            expected_output = expect["output"]
            if payload != expected_output.encode("utf-8"):
                return VectorFailure(
                    vector_id,
                    f"rendered output mismatch: expected {expected_output!r}, "
                    f"got {payload.decode('utf-8', errors='replace')!r}",
                )
        return None
    expected_code = expect.get("code")
    if token != expected_code:
        return VectorFailure(vector_id, f"expected status '{expected_code}', "
                                        f"the runner said '{token}'")
    return None


def run_selftest(fragment: Any, root: str) -> tuple[str, list[str]]:
    """Does the validator reach the documented verdict on one fragment?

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


def synthetic_root(tmp: str, name: str, with_vectors: bool) -> str:
    """A throwaway repository root the runner accepts as `--root`.

    `--root` names a repository root, not a directory holding vectors, so the
    layout has to be complete or the runner looks for its corpus one level too
    deep. Validation also always reads an error registry, so every synthetic
    root carries the shipped one: without it a corpus is refused for a reason
    that has nothing to do with the rule the case is named after.
    """
    root = os.path.join(tmp, name)
    if with_vectors:
        os.makedirs(os.path.join(root, "tests", "conformance", "vectors"), exist_ok=True)
    os.makedirs(os.path.join(root, "schema"), exist_ok=True)
    shutil.copyfile(
        os.path.join(REPO, "schema", "errors.yaml"),
        os.path.join(root, "schema", "errors.yaml"),
    )
    return root


def harness_selftest(root: str) -> int:
    """Prove the runner refuses a corpus it cannot trust, and accepts one it can.

    The vector-file self-test covers document-level rules. These cover the ones
    a vector fragment cannot express: a corpus that is not there at all, a file
    that is not valid YAML, and files whose YAML is valid but whose merge keys
    would settle a verdict out of sight. The accepted case is the mirror image
    and guards the other direction - a loader written to be strict about a
    corpus must still read the YAML the corpus is written in.
    """
    failures = 0
    with tempfile.TemporaryDirectory() as tmp:
        # Each case names the finding the runner has to report. The exit code on
        # its own is not enough: a corpus refused for an unrelated reason - a
        # directory the case never created, a registry it never copied - is also
        # non-zero, and the case then proves nothing about its own rule.
        cases = {
            "an absent vector directory": (None, "empty-vector-directory"),
            "an unparseable vector file": (
                "schema_version: 1\n  suite: selftest\n", "unparseable"),
            # Valid YAML, and `reject` is what the runner would keep without a
            # strict loader. It must be refused, not read as an accept.
            "a vector file with a repeated key": ((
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
            ), "unparseable"),
            # The same repeat, hidden where PyYAML copies pairs instead of
            # constructing them: the merge source never reaches
            # `construct_mapping`, so only checking the original nodes catches
            # it. Without that, `reject` runs, the declared `accept` never
            # does, and the corpus reports green.
            "a repeated key inside a merge source": ((
                "schema_version: 1\n"
                "suite: selftest\n"
                "provenance:\n"
                "  source: okaki\n"
                "  licence: MIT\n"
                "  reference_record: selftest\n"
                "vectors:\n"
                "  - id: repeated-in-merge\n"
                "    description: a verdict declared twice inside the merged mapping\n"
                "    input: {}\n"
                "    expect:\n"
                "      <<: {verdict: accept, verdict: reject}\n"
                "      reason: bad-schema-version\n"
            ), "unparseable"),
            # PyYAML expands several merge keys in order and lets the last
            # source win, so a second `<<` settles a verdict out of sight.
            "a vector file merged twice": ((
                "schema_version: 1\n"
                "suite: selftest\n"
                "provenance:\n"
                "  source: okaki\n"
                "  licence: MIT\n"
                "  reference_record: selftest\n"
                "vectors:\n"
                "  - id: merged-twice\n"
                "    description: one mapping merged twice\n"
                "    input: {}\n"
                "    expect:\n"
                "      <<: {verdict: accept}\n"
                "      <<: {verdict: reject}\n"
                "      reason: bad-schema-version\n"
            ), "unparseable"),
            # The two spellings of one key, which PyYAML only makes equal while
            # it flattens. Comparing the unresolved keys would read them as
            # different keys and let the second silently replace the first. This
            # case names the duplicate rather than the finding token, because
            # refusing the file for any parse error would not show the rule
            # fired: an unresolved `=` key is refused too.
            "a value-tagged key spelled twice": ((
                "schema_version: 1\n"
                "suite: selftest\n"
                "provenance:\n"
                "  source: okaki\n"
                "  licence: MIT\n"
                "  reference_record: selftest\n"
                "vectors:\n"
                "  - id: value-key-twice\n"
                "    description: an unquoted `=` key beside a quoted one\n"
                "    input:\n"
                "      payload: {=: 1, \"=\": 2}\n"
                "    expect:\n"
                "      verdict: reject\n"
                "      reason: bad-schema-version\n"
            ), "found duplicate key"),
        }
        for index, (label, (body, reason)) in enumerate(cases.items()):
            root = synthetic_root(tmp, f"case{index}", body is not None)
            if body is not None:
                with open(
                    os.path.join(root, "tests", "conformance", "vectors", "broken.yaml"),
                    "w", encoding="utf-8",
                ) as handle:
                    handle.write(body)
            completed = subprocess.run(
                [sys.executable, SCRIPT, "--root", root], capture_output=True, text=True,
            )
            output = (completed.stdout + completed.stderr).strip()
            if completed.returncode == 0:
                print(f"FAIL self-test: {label} exited 0", file=sys.stderr)
                failures += 1
            elif reason not in output:
                print(f"FAIL self-test: {label} was refused for the wrong reason: "
                      f"expected {reason}, runner said {output}", file=sys.stderr)
                failures += 1

        # A corpus that inherits a vector through a `<<` merge has to run, and
        # so does one that merges a mapping under an anchor and then reuses that
        # mapping directly. Flattening leaves the source holding inherited keys
        # beside its own, so rescanning it would read the override of `reason`
        # as a repeat and refuse a corpus that asserts three verdicts correctly.
        # The inherited vector also carries an unquoted `=` key, which a check
        # that runs before flattening has to resolve the way PyYAML does.
        accepted = synthetic_root(tmp, "accepted", with_vectors=True)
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
                "    input:\n"
                "      payload: {=: 1}\n"
                "    expect:\n"
                "      verdict: reject\n"
                "      reason: bad-schema-version\n"
                "  - <<: *base\n"
                "    id: merge-inheritor\n"
                "  - id: anchored-expect\n"
                "    description: the mapping a later vector merges and reuses\n"
                "    input: {}\n"
                "    expect: &anchored\n"
                "      verdict: reject\n"
                "      reason: bad-schema-version\n"
                "  - id: merge-and-override\n"
                "    description: merges the anchored mapping and overrides a reason\n"
                "    input: {}\n"
                "    expect:\n"
                "      <<: &derived\n"
                "        <<: *anchored\n"
                "        reason: empty-vector-set\n"
                "  - id: reuse-merged-source\n"
                "    description: reuses the merged mapping directly\n"
                "    input: {}\n"
                "    expect: *derived\n"
            )
        completed = subprocess.run(
            [sys.executable, SCRIPT, "--root", accepted], capture_output=True, text=True,
        )
        if completed.returncode != 0:
            output = (completed.stdout + completed.stderr).strip()
            print("FAIL self-test: a corpus inheriting a vector through a merge key "
                  f"did not run: {output}", file=sys.stderr)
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
        binaries: dict[str, str] = {}
        for name, document in documents:
            suite = document.get("suite") if isinstance(document, dict) else None
            if suite not in IMPLEMENTED:
                print(f"error: {name}: suite '{suite}' has no implementation "
                      f"({SUITES.get(suite, 'unknown suite')})", file=sys.stderr)
                return 1
            if suite in ENGINE_SUITES and suite not in binaries:
                binary = locate_runner(root)
                if binary is None:
                    print(f"error: {name}: suite '{suite}' needs the C++ conformance "
                          f"runner; build target okaki_conformance_runner "
                          f"(cmake -S engine -B build && cmake --build build --target "
                          f"okaki_conformance_runner) or set OKAKI_CONFORMANCE_RUNNER",
                          file=sys.stderr)
                    return 1
                binaries[suite] = binary
            for entry in document.get("vectors", []):
                ran += 1
                if suite == "selftest":
                    expect = entry.get("expect", {}) if isinstance(entry, dict) else {}
                    verdict, reasons = run_selftest(entry.get("input"), root)
                    if verdict != expect.get("verdict") or (
                        isinstance(expect.get("reason"), str) and expect["reason"] not in reasons
                    ):
                        failures.append(VectorFailure(
                            entry.get("id", "<no id>"),
                            f"expected verdict '{expect.get('verdict')}' with reason "
                            f"'{expect.get('reason')}', got '{verdict}' with reasons {reasons}",
                        ))
                else:
                    failure = run_engine_vector(binaries[suite], suite, entry)
                    if failure is not None:
                        failures.append(failure)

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