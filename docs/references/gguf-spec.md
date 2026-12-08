# GGUF file format specification

```yaml
reference_id: gguf-spec
canonical_url: https://github.com/ggml-org/ggml/blob/master/docs/gguf.md
name: GGUF file format specification
category: standard
reviewed_revision: bb877c0 (ggml repo HEAD at observation; docs/gguf.md last touched cd6d2b7)
license_at_revision: "MIT (observed via GitHub license detection on ggml repo at bb877c0; the spec document carries no separate license statement — legal review required before any derivative documentation)"
reviewed_at: 2026-12-01
reviewed_materials:
  - https://github.com/ggml-org/ggml/blob/master/docs/gguf.md
design_topics:
  - model file loader (M3)
  - tokenizer metadata model (M3)
  - model validation and quarantine inputs (M4)
  - tensor type-code acceptance (OD-8)
code_copied: false
identifiers_copied: false
document_text_copied: false
independent_specification_created: true
related_decisions:
  - M3 model ingest (loader/tokenizer, independent implementation per REF-002/REF-003)
  - OD-8 tensor type-code acceptance (docs/design.md §16)
reviewer: PSE (M0 review)
```

Note (REF-005 observation basis): license text observed through the GitHub
license-detection API on the repository hosting the spec; not a per-document
legal determination. okaki's own GGUF handling is specified independently in
this repository's design; no code or document text is copied.

## Observed tensor type-code facts (OD-8 observation record)

This section is a separate observation added for `docs/design.md` §16 OD-8. It
records what the reference says about tensor `type` codes at one pinned
revision, so that a parser-side rejection list is traceable to a document rather
than invented in code. It is okaki's own derived record: the codes and their
numeric values are facts about an external format, written out here in okaki's
own words, and no upstream prose is reproduced.

```yaml
observation_id: gguf-spec-type-codes
derived_from: gguf-spec
canonical_url: https://github.com/ggml-org/ggml/blob/master/docs/gguf.md
authoritative_source: include/ggml.h (enum ggml_type) — the spec document states it is
  a mirror of that header and that the header "gains new values over time"
observed_revision: bb877c0 (same revision as the gguf-spec record above)
observed_at: 2026-12-07
observed_materials:
  - https://github.com/ggml-org/ggml/blob/master/docs/gguf.md
  - https://github.com/ggml-org/ggml/blob/master/include/ggml.h
highest_defined_code: 43
type_count: 44
code_copied: false
document_text_copied: false
reviewer: PSE (M3 review)
```

**Removed IDs.** At the pinned revision the reference leaves these codes
unassigned because upstream retired support for them. okaki rejects a file
declaring any of them at tensor-table parse time (OD-8, option B-removed-only),
because okaki carries no block geometry for them either:

| Code | Upstream name (as recorded in the reference) | Upstream note |
|---|---|---|
| 4 | `Q4_2` | support removed |
| 5 | `Q4_3` | support removed |
| 31 | `Q4_0_4_4` | support removed from GGUF files |
| 32 | `Q4_0_4_8` | unassigned in the reference |
| 33 | `Q4_0_8_8` | unassigned in the reference |
| 36 | `IQ4_NL_4_4` | unassigned in the reference |
| 37 | `IQ4_NL_4_8` | unassigned in the reference |
| 38 | `IQ4_NL_8_8` | unassigned in the reference |

The "upstream note" column records the *strength* of each observation, because
the reference is not uniform: only codes 4 and 5 carry an explicit removal
statement, 31–33 are grouped under a removal statement addressed to the first
member, and 36–38 are simply absent. Every one of the eight is unassigned in the
authoritative header at the pinned revision, which is the property okaki's check
actually depends on.

**What is deliberately not pinned.** The set of *accepted* codes is not recorded
here as an allowlist, and `kMaxGgufTensorType` in
`engine/core/include/okaki/gguf_tensor_table.h` stays a ceiling rather than a
membership test. The reference itself states the type enum is authoritative in a
header that "gains new values over time"; a pinned accepted set would therefore
reject a valid new model the moment upstream adds a type, which is an
availability regression rather than a fail-closed win. OD-8 records the same
reasoning and its refresh rule.

**Refresh rule.** Re-derived by review, never by test. Vendoring the upstream
header to compare against it is barred by REF-002/REF-003, so there is no
automated comparison available. When this record is re-reviewed at a new upstream
revision, the removed-ID table above is re-derived from that revision, the diff is
recorded in `docs/development-plan.md` §12, and a newly removed code becomes
rejected only once the table says so. The table, not the code, is the gate.
