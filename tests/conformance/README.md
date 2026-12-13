# Conformance vector suite

Independent correctness tests for the algorithm implementations, as REF-008
requires, using only public specifications and license-verified community
vectors (A-5). Design §14.2 names this the *conformance* layer: it sits above
the unit tests, so a vector that fails says "the implementation disagrees with
the specification", not "a function is broken".

The harness landed as a skeleton in PR-025a. It validates, routes, and reports vectors. The
`gguf` and `template` suites execute against the real engine implementation through a
test-only C++ runner (see below); `tokenizer`, `api`, and the harness self-test need nothing
beyond the runner itself.

## Layout

```
tests/conformance/
  README.md              this file: the vector file format
  run_conformance.py     runner, validator, and harness self-test
  vectors/               one YAML corpus per suite, e.g. gguf.yaml
```

## Running

```bash
python3 tests/conformance/run_conformance.py              # run the corpus
python3 tests/conformance/run_conformance.py --self-test  # also test the harness
python3 tests/conformance/run_conformance.py --root DIR   # validate another tree
```

Exit code `0` means every vector ran and matched. Exit code `1` means a vector
failed, a corpus was rejected, or a suite has no implementation. The CI job
`Conformance vectors` runs this on every change under `tests/conformance/`,
`schema/`, `docs/references/`, or `engine/core/` (the runner compiles against the
whole core, so a core change re-runs the corpus).

Requires Python 3 and `pyyaml`, matching the `codegen-drift` CI job. The
engine-backed suites additionally require the C++ conformance runner binary
(built by the same job; see below).

## Engine-backed suites: the C++ conformance runner

The `gguf` and `template` suites run vectors against the real parser and renderer,
not a reimplementation in the harness: `engine/core/tests/conformance_runner.cpp`
builds as a test-only executable (`okaki_conformance_runner`) that links `okaki_core`
and answers one vector per invocation. It is not part of `okaki-engine` and has no
runtime role.

The binary is found through `OKAKI_CONFORMANCE_RUNNER` when that variable is set
(a set-but-missing path is an error, never a fallback), otherwise by probing the
usual build directories under `--root`. Build it with:

```bash
cmake -S engine -B build && cmake --build build --target okaki_conformance_runner
```

A missing binary is a hard error, never a skip. The harness materialises each
vector's `input` as the runner's files, compares the runner's status token and
rendered bytes against `expect`, and fails closed on a runner error exit, a status
mismatch, or an output mismatch.

Vector input shapes:

| Suite | `input` | `expect` |
| ----- | ------- | -------- |
| `gguf` | `bytes`: the whole GGUF file as a lowercase-free hex string | `ok`, `code` |
| `template` (parse) | `template`: the template source | `ok`, `code` |
| `template` (render) | `template` plus `context`: a JSON object declaring the context variables | `ok`, `code`, `output`: the exact rendered bytes as a string |

A `template` vector that pins `output` without a `context` is refused at
validation (`missing-input`): the pinned bytes could never have been rendered.

## Vector file format

One file per suite, `vectors/<suite>.yaml`:

```yaml
schema_version: 1          # required, currently the only supported value
suite: gguf                # required, see the suite registry below
provenance:                # required; A-5 has no unlicensed or unattributed vector
  source: "GGUF specification, https://github.com/ggml-org/ggml/blob/master/docs/gguf.md"
  licence: MIT             # SPDX id, must be in the allowlist
  reference_record: gguf-spec   # docs/references/<record>.md, or "selftest"
vectors:                   # required, at least one entry
  - id: gguf-truncated-header      # required, unique across the whole corpus
    description: "A file whose header claims more tensors than it contains."
    input:                         # required, any structure the suite understands
      bytes: "0000..."
    expect:
      ok: false                    # required: the expected outcome
      code: OKK-MDL-GGUF-MALFORMED # required when ok is false; must be registered
```

Field rules the runner enforces:

| Field | Rule |
| ----- | ---- |
| `schema_version` | must equal `1`; a document from another version is refused |
| `suite` | must be a known suite (below) |
| `provenance.source` | non-empty; names the specification or upstream repository |
| `provenance.licence` | non-empty SPDX id inside the allowlist |
| `provenance.reference_record` | `selftest`, or a file in `docs/references/` |
| `vectors` | a non-empty list |
| `vectors[].id` | non-empty, unique across every file in `vectors/` |
| `vectors[].description` | non-empty; says what the vector checks |
| `vectors[].input` | present; structure is the suite's business |
| `vectors[].expect` | present, with the fields the suite defines |
| `vectors[].expect.ok` | boolean; required for every suite except `selftest` |
| `vectors[].expect.code` | a code registered in `schema/errors.yaml`, required when `ok: false` |
| `vectors[].expect.output` | string; `template` renders only, and pins the exact rendered bytes only with an `input.context` |

Unknown fields are rejected at every level. A field the runner does not
understand would otherwise be silently ignored, and a vector whose expectation
was dropped is worse than no vector at all.

## Fail-closed rules

These exist so a broken corpus cannot present as a green build:

- `vectors/` missing or empty — the job has nothing to run, so it fails.
- a file that does not parse as YAML.
- a file that repeats a mapping key, including one a `<<` reaches. PyYAML would
  keep the last value and drop the first, so a vector could declare a verdict
  twice and only the second one would ever run. A `<<` merge key is not itself a
  repeat: PyYAML expands it before the pairs are built, and a field the mapping
  declares itself overrides what it inherits, which is the merge's documented
  precedence rather than a dropped assertion. Merging the same mapping into two
  places, or merging it and then aliasing it directly, stays allowed, because
  nothing there declares a key twice. A repeat counts across spellings: a plain
  `=` is the same key as `"="`, which PyYAML only shows once it has retagged the
  plain form.
- a mapping merged twice. PyYAML expands several merge keys in order and lets the
  last source win, so the second `<<` would settle a verdict out of sight.
- a `<<` that does not reach a mapping.
- missing or empty `provenance`, `source`, `licence`, or `reference_record`.
- a licence outside the allowlist.
- a `reference_record` with no matching file in `docs/references/`.
- an unknown suite name.
- an empty `vectors` list.
- a duplicate `id` anywhere in the corpus.
- a negative vector whose `code` is not registered in `schema/errors.yaml`.
- a `template` vector whose `expect.output` has no `input.context` to render with.
- an engine-backed suite with no runner binary at hand — an error, never a skip.
- a suite that is known but not implemented — an error, never a skip.

`--self-test` adds seven cases a YAML fragment cannot express. Six must be
refused, each for the finding it is named after: a corpus with no `vectors/`
directory, a file that is not valid YAML, a file that is valid YAML but repeats a
key, a file that repeats a key inside the mapping a `<<` reaches, a file that
merges one mapping twice, and a file that spells one key two ways, once as a
plain `=` and once as `"="`. The seventh must run: a corpus whose second vector
inherits its `input` and `expect` from the first through a `<<` merge, and whose
later vectors merge an anchored mapping, override one of its fields, and then
reuse that merged mapping directly. The mapping the second vector inherits from
carries a plain `=` key, so the accepted corpus exercises the same retagging the
sixth case checks from the other side.

## Suite registry

| Suite | Status | Vectors check |
| ----- | ------ | ------------- |
| `selftest` | implemented (PR-025a) | the harness validator itself |
| `gguf` | runner-ready; corpus lands with PR-023b-2 | GGUF header, metadata, and tensor-table decoding |
| `tokenizer` | pending PR-025b; merge-format vectors wait on OD-10 (#157) | BPE / SentencePiece encode and decode round-trips |
| `template` | runner-ready; corpus lands with PR-026b | the bounded Jinja-subset chat renderer |
| `api` | pending M7 | OpenAI- and Anthropic-compatible response conformance |

A vector naming a suite that is not yet implemented fails the run and names the
PR that will register it. Do not "fix" that by deleting the vector or by
teaching the runner to skip.

Where each suite's vectors come from, which upstream candidates were rejected
and why, and what blocks each suite is recorded in
[`docs/references/conformance-vectors.md`](../../docs/references/conformance-vectors.md).
That is the A-5 sourcing decision; a corpus file's `provenance` block points at
it rather than restating it.

## Adding vectors

1. Confirm the source is a public specification or a community corpus under an
   allowlisted licence, and record the sourcing decision in
   `docs/references/conformance-vectors.md`. If it is not, stop: that is a
   licence decision, not a test change (A-5).
2. Open or update the Reference Record in `docs/references/` so the provenance
   has somewhere to point.
3. Add the vectors to `vectors/<suite>.yaml`, with ids that do not collide with
   any existing id.
4. A negative vector needs an error code from `schema/errors.yaml`. If no code
   fits, register one first (`python3 scripts/gen_errors.py`) — a vector that
   fails with an unregistered code is not traceable.
5. Run `python3 tests/conformance/run_conformance.py --self-test` locally.

## The `selftest` suite

`selftest` is the harness testing itself, which is why it ships with the
skeleton rather than with the first implementation. Each entry's `input` is a
candidate vector document and each `expect` names the verdict the validator must
reach:

```yaml
  - id: selftest-reject-unlicensed
    description: A licence outside the allowlist is refused even when it is named.
    input:
      schema_version: 1
      suite: selftest
      provenance: { source: "...", licence: Proprietary, reference_record: selftest }
      vectors: [ ... ]
    expect:
      verdict: reject
      reason: unlicensed
```

`reason` is checked for membership in the set of reasons the run produced, not
for equality with the whole list, so a vector still passes when the validator
also reports an adjacent finding. The rule tokens live in `KNOWN_REASONS` in
`run_conformance.py`; a new rule without a token there is a harness defect.

## Licence allowlist

`LICENCE_ALLOWLIST` in `run_conformance.py` mirrors the dependency allowlist in
`deny.toml`: `MIT`, `Apache-2.0`, `Apache-2.0 WITH LLVM-exception`,
`BSD-3-Clause`, `ISC`, `Unicode-DFS-2016`, `Unicode-3.0`, `Zlib`.

It is a separate list on purpose. `deny.toml` governs what the build links
against; this governs what enters the repository as test data, which is a
different question with a different answer. Widening either is a policy
decision that needs a licence note in `docs/references/`.