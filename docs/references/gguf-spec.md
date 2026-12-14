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
  - OD-10 tokenizer merge-element encoding (docs/design.md §16)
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

## Observed metadata key facts (PR-024a observation record)

This section is a separate observation added for PR-024a (RT-ADM-002, design
§3.2) and extended by the subsection below for PR-025b (REF-008, design §7.3).
It records what the reference says about the metadata key-value namespace
at the same pinned revision, so the key names and the value shapes that
`engine/core/src/gguf_metadata.cpp` and `engine/core/src/tokenizer.cpp` accept are
traceable to a document rather than invented in code. It is okaki's own derived
record. The key names themselves
are the format's wire identifiers and cannot be paraphrased, so they are recorded
as-is; every statement around them is okaki's.

```yaml
observation_id: gguf-spec-metadata-keys
derived_from: gguf-spec
canonical_url: https://github.com/ggml-org/ggml/blob/master/docs/gguf.md
observed_revision: bb877c0 (same revision as the gguf-spec record above)
observed_at: 2026-12-08
observed_materials:
  - https://github.com/ggml-org/ggml/blob/master/docs/gguf.md
code_copied: false
identifiers_copied: true
identifiers_copied_reason: >-
  A metadata key is a wire identifier the writer emits byte for byte; recording
  a paraphrase of it would make the record unusable. No upstream prose is
  reproduced.
document_text_copied: false
related_decisions:
  - PR-024a engine-side metadata extraction
  - PR-025b tokenizer vocabulary load
reviewer: PSE (M3 review)
```

**Key shape.** The reference defines a key as ASCII, hierarchical, and made of
dot-separated segments that are each written in lower snake case, with a ceiling
of 65535 bytes per key. Architecture-dependent keys are prefixed with the
architecture name rather than with a fixed namespace, which is why the
tokenizer keys below carry a `ggml` segment while the chat template does not.

**Keys PR-024a extracts.** "Required" is the reference's own marking. "Reported
as" is what the extraction layer hands to the control plane; none of these is
defaulted when absent.

| Key | Reference type | Required | Reported as |
|---|---|---|---|
| `general.architecture` | string | yes | the identifier, checked as below |
| `general.quantization_version` | uint32 | if any tensor is quantized | the raw integer |
| `general.file_type` | uint32 | no | the raw enumerated code |
| `tokenizer.ggml.model` | string | for an embedded vocabulary | the identifier, checked as below |
| `tokenizer.ggml.tokens` | array[string] | for an embedded vocabulary | the element count, as the vocabulary size |
| `tokenizer.ggml.merges` | array[string] | no | the element count |
| `tokenizer.ggml.bos_token_id` | uint32 | no | the raw integer |
| `tokenizer.ggml.eos_token_id` | uint32 | no | the raw integer |
| `tokenizer.chat_template` | string | no | the raw bytes, unmodified |

**Identifier shape, an okaki rule rather than a reference one.** The reference
constrains a *key*, not the value of `general.architecture` or
`tokenizer.ggml.model`, so the accepted shape is okaki's own bound and is recorded
here so it is a decision instead of a private constant: non-empty, at most
`kMaxIdentifierBytes` bytes, and spelled with letters, digits and the separators
`.`, `_`, `-`. Case is deliberately unrestricted — the value is reported verbatim
and this layer never uses it as a key or a path, so a case rule would only refuse
a writer that capitalised its own name. Whitespace, control characters, quotes,
path and header separators and non-ASCII bytes are refused, because those are what
turn an identifier into an injection surface once it reaches a diagnostic line or
a registry key. The bound is a shape rule, not an allowlist: `some-new-family` is
accepted and reported.

Two facts about the reference drive the accepted types. It states that a reader
should handle both 32- and 64-bit declarations of the same integer field, so the
extraction accepts every integer width and checks the value against the
destination rather than the declaration. And it states that for an omitted pair
the reader should "assume that the value is unknown and either default or error
as appropriate" — okaki takes neither half here: the extraction layer reports
absence and leaves the default-or-error decision to registration (PR-024b) and
template policy (PR-026c).

**Keys observed and deliberately not extracted.** Recorded so that a later PR
does not have to re-derive them, and so the absence is a decision rather than an
oversight:

| Key | Reference type | Why not extracted |
|---|---|---|
| `general.alignment` | uint32 | the reader already fixes its own alignment and verifies the file against it |
| `general.name`, `.author`, `.version`, `.organization`, `.license`, `.uuid`, `.tags` | string or array[string] | provenance, not an admission input |
| `<architecture>.context_length`, `.embedding_length`, `.block_count`, `.attention.head_count`, `.rope.freq_base`, … | integers | admission planning reads them, but the key prefix is the architecture name, so accepting them needs the architecture-prefixed namespace the planner will own |
| `tokenizer.huggingface.json`, `tokenizer.rwkv.world` | string | carried by other tokenizer families |

The remaining `tokenizer.ggml.*` keys were left here for PR-025b to pick up, and
are recorded in the subsection below rather than deleted, so the hand-over stays
traceable.

### Keys PR-025b extracts (tokenizer vocabulary)

`engine/core/src/tokenizer.cpp` loads the vocabulary from the same metadata block.
The summary still does not carry these keys, which is why they are absent from the
two tables above: `GgufModelSummary` is a planning input, this is the tokenizer's.

| Key | Reference type | Reported as |
|---|---|---|
| `tokenizer.ggml.tokens` | array[string] | the vocabulary itself, borrowed from the file, never copied |
| `tokenizer.ggml.scores` | array[float32] or array[float64] | the scores, only when their length equals the vocabulary's |
| `tokenizer.ggml.token_type` | array[int32] | the types, only when their length equals the vocabulary's and every value is one the reference enumerates |
| `tokenizer.ggml.merges` | array[string] | validated element by element under `gguf-spec-merges-element`; a table that validates is retained (see below) |
| `tokenizer.ggml.added_tokens` | array[string] | accepted only when empty (see below) |
| `tokenizer.ggml.unknown_token_id`, `.separator_token_id`, `.padding_token_id` | uint32 | the raw integer; `.bos_token_id` and `.eos_token_id` are range-checked here but reported by the summary, which owns them |

A vocabulary that is absent, or present but empty, is refused rather than defaulted:
there is nothing to encode with, and inventing one would be the silent degradation
the loader exists to prevent.

**How `merges` and `added_tokens` are judged.** The reference defines an empty
`merges` as the *atomic* vocabulary and a non-empty one as a pair-merge
vocabulary that reproduces `tokens` by repeatedly merging a base alphabet. An
*empty* `merges` is accepted as the atomic vocabulary — it carries no capability
the atomic loader lacks; the gate is on what the array says, not on the key being
present. A *non-empty* `merges` is validated element by element under the pinned
encoding `gguf-spec-merges-element` below (element = two vocabulary pieces joined
by a single 0x20, array order = precedence, lowest-rank applicable pair applied
to a fixpoint) and, when every element resolves, the table is retained for the
merge application; a table that fails any element is refused fail-closed. Shape
malformations (not a string, empty, lacking a separator, carrying more than one
separator, empty piece) report `OKK-TKN-MALFORMED`; a well-formed table the
loader refuses to apply (a piece that does not resolve to exactly one vocabulary
entry, a duplicated pair, a result typed `control` or `unused`) reports
`OKK-TKN-MERGE-DEPENDENT`. Neither refusal is repaired or truncated — a
truncated table would load a vocabulary the file does not describe.
`added_tokens` is the reference's mechanism for tokens outside `tokens`, which the loader cannot express
at all, so it is refused for the same reason and under `OKK-TKN-UNSUPPORTED`: that
is a capability gap in okaki, not a bad file.

**What the reference's own wording decides.** It documents the score array as
float32 or float64, so both declared widths are accepted and the value is never
interpreted here — a score is only ever read by the sampler. And it enumerates the
token types it knows as a closed set, so a value outside that set is refused. That
is the opposite of the allowlist stance taken above for the family and the file
type, and the difference is not inconsistency: the type set changes what a token
*means* to the encoder, while a new family name or file-type code only adds a
writer okaki could still serve.

**What is deliberately not pinned.** Neither the accepted value of
`tokenizer.ggml.model` nor the set of accepted `general.file_type` codes is
recorded here as an allowlist, and the extraction layer keeps both as reported
values. The reference enumerates the families and the file-type codes it knows
about today and marks some of them as retired; pinning either set would reject a
valid new model the moment upstream adds one. That is the same reasoning
`gguf-spec-type-codes` records above, reached from the other direction: an
unlisted identifier is reported, not refused. No retired member of either set is
refused today, because no decision record says to; that gap is left visible here
rather than closed silently in code.

**Refresh rule.** As for `gguf-spec-type-codes`: re-derived by review at a new
upstream revision, never by test, because REF-002/REF-003 bar vendoring the
upstream document to diff against it. A new required key, a changed type, or a
retired member becomes an extraction change only once this record says so.

## Observed tokenizer key facts (tokenizer-load observation record)

This section is a separate observation added for the tokenizer-load task (M3,
`tokenizer.ggml.*` consumption). It records what the reference says about the
tokenizer key namespace at the same pinned revision, so a tokenizer loader is
traceable to a document rather than invented in code. It is okaki's own derived
record: the key names are the format's wire identifiers and are recorded as-is,
while every statement around them is okaki's.

```yaml
observation_id: gguf-spec-tokenizer
derived_from: gguf-spec
canonical_url: https://github.com/ggml-org/ggml/blob/master/docs/gguf.md
observed_revision: bb877c0 (same revision as the gguf-spec record above)
observed_at: 2026-12-10
observed_materials:
  - https://github.com/ggml-org/ggml/blob/master/docs/gguf.md
code_copied: false
identifiers_copied: true
identifiers_copied_reason: >-
  A metadata key is a wire identifier the writer emits byte for byte; recording
  a paraphrase of it would make the record unusable. No upstream prose is
  reproduced.
document_text_copied: false
related_decisions:
  - PR-025b tokenizer load (M3)
  - OD-10 merge-pair encoding, resolved option B (docs/design.md §16); the
    de-facto element form is recorded separately in `gguf-spec-merges-element`
  - gguf-spec-metadata-keys above, which already records the summary-side subset
reviewer: PSE (M3 review)
```

**Three families, and the reference ranks them.** The reference splits tokenizer
description into an embedded GGML vocabulary, a Hugging Face `tokenizer.json`
carried verbatim, and executor-specific leftovers (RWKV World, plus the chat
template). It states that the embedded vocabulary may be *less* accurate than the
model's original tokenizer, that a more accurate supported tokenizer should be
preferred when one exists, and that the embedded form "is not guaranteed to be
standardized across models". That third statement is why nothing in this section
is turned into an allowlist: the reference itself disclaims stability.

**GGML vocabulary keys.** "Parity" marks the invariants the reference states
explicitly; everything else is left to the writer.

| Key | Reference type | Parity | What the reference adds |
|---|---|---|---|
| `tokenizer.ggml.model` | string | — | names the sub-tokenizer; see the four known values below |
| `tokenizer.ggml.tokens` | array[string] | — | the vocabulary, indexed by the token ID the model uses |
| `tokenizer.ggml.scores` | array[float32] | same length and index as `tokens` | per-token score or probability; absent means every token is equally likely |
| `tokenizer.ggml.token_type` | array[int32] | same length and index as `tokens` | a per-token class; see the enumeration below |
| `tokenizer.ggml.merges` | array[string] | — | the merge table; absent means the tokens are atomic, i.e. no merges apply |
| `tokenizer.ggml.added_tokens` | array[string] | **none stated** | tokens added after training |

The known `tokenizer.ggml.model` values at this revision are `llama` and
`replit` (both SentencePiece), `gpt2` (GPT-2 / GPT-NeoX style BPE) and `rwkv`.
The known `tokenizer.ggml.token_type` values are 1 normal, 2 unknown, 3 control,
4 user-defined, 5 unused and 6 byte. Both lists are recorded as observations, not
as accepted sets, for the reason the reference gives for the whole section: it
describes what exists today.

**The five special-token IDs.** `tokenizer.ggml.bos_token_id`, `.eos_token_id`,
`.unknown_token_id`, `.separator_token_id` and `.padding_token_id` are all
`uint32`, one per role (beginning of sequence, end of sequence, unknown,
separator, padding). None is marked required, and the reference states no
relationship between them, so a file may declare any subset.

**What the reference does not define: the merge element.** This is the gap that
blocks a BPE loader, and it is recorded here rather than filled in by inference.
The reference says only that `tokenizer.ggml.merges` holds the merges and that
when it is absent the tokens are atomic. It does not say how one element encodes
a merge: no separator, no ordering rule for the pair, no statement of whether the
element is a pair of vocabulary indices, a pair of strings, a hex or base-64
blob, or whether the table is ordered by merge precedence. Every one of those is
needed to apply a merge, and none is answerable from this document. Guessing any
of them would produce a tokenizer that silently mis-tokenizes, which is the
failure mode REF-002/REF-003 and the no-guessing rule exist to prevent. The gap
is raised as an open decision rather than resolved in code. It was: §16 OD-10
resolved it (option B, owner decision 2026-12-13) by pinning the de-facto
element form as a separately sourced observation, `gguf-spec-merges-element`
below — that record, not this one, is what the merge loader cites.

**What is deliberately not pinned.** No allowlist is recorded for
`tokenizer.ggml.model`, for `tokenizer.ggml.token_type`, or for the special-token
roles, and this record infers no element encoding for `tokenizer.ggml.merges` —
that gap is filled by the separately sourced `gguf-spec-merges-element` record
below, not by inference from this document. The
summary-side record above (`gguf-spec-metadata-keys`) already explains why an
unlisted identifier is reported rather than refused; the same reasoning applies
here with more force, because the reference disclaims standardization for this
whole family.

**Refresh rule.** As for the two records above: re-derived by review at a new
upstream revision, never by test, because REF-002/REF-003 bar vendoring the
upstream document to diff against it. A new key, a changed type, a new parity
invariant, or a documented merge encoding becomes a loader change only once this
record says so.

## Observed de-facto `tokenizer.ggml.merges` element encoding (merge-element observation record)

The record above deliberately left the merge element undefined, and §16 OD-10
resolved that gap (option B, owner decision 2026-12-13) by pinning the form the
GGUF ecosystem has converged on. The pinned reference still does not define the
element, so this record pins it as a **de-facto observation from the named
sources below, not as a specification** — it is okaki's own derived record, and
it follows the same refresh rule: re-derived by review at a new revision, never
by test.

```yaml
observation_id: gguf-spec-merges-element
derived_from: gguf-spec
canonical_url: https://github.com/ggml-org/ggml/blob/master/docs/gguf.md
observed_revision: de-facto sources below as observed 2026-12-13; the derived gguf.md text remains at bb877c0
observed_at: 2026-12-13
observed_materials:
  - https://github.com/ggml-org/llama.cpp/blob/master/src/llama-vocab.cpp
  - https://github.com/ggml-org/llama.cpp/blob/master/gguf-py/gguf/vocab.py
  - https://github.com/huggingface/tokenizers/blob/main/docs/source-doc-builder/guides/tokenizer-json.mdx
  - https://github.com/openai/gpt-2/blob/master/src/encoder.py
code_copied: false
identifiers_copied: true
identifiers_copied_reason: >-
  The separator byte, the pair order, and the precedence order are wire-format
  facts a writer emits byte for byte; a paraphrase would make the record
  unusable. No upstream prose is reproduced.
document_text_copied: false
related_decisions:
  - "OD-10 merge-pair encoding, resolved option B (docs/design.md §16, issue #157)"
  - "gguf-spec-tokenizer above, which deliberately leaves the element open"
reviewer: owner (decision on issue #157, 2026-12-13)
```

**Observed element form.** Each element is one string: two pieces exactly as
they appear in `tokenizer.ggml.tokens`, joined by exactly one ASCII space
(0x20). The GGUF writer emits a merge by joining the two pieces with a single
space, and the Hugging Face `tokenizer.json` converter reads the 1.0 `"a b"`
string form into the 2.0 two-element pair form with the same single-space
split, so the two ecosystems round-trip through this shape. The first 0x20 is
the separator: writers preserve the invariant that a piece contains no 0x20 — a
space *inside* a piece is written as the replacement character (`Ġ`, U+0120),
not a raw space — and readers split at the first space with no unescaping,
trimming, or other normalisation.

**Observed precedence and application.** Array order is merge precedence:
index 0 is the highest precedence. The canonical algorithm — the GPT-2 encoder
and the BPE readers for GGUF alike — applies the lowest-rank applicable
adjacent pair repeatedly until no rule fires, never across pre-token boundaries.

**What remains okaki's own policy, not an observation.** The reference dictates
none of the following, and §16 OD-10 chose them for okaki: a table with a
duplicated pair or a piece that resolves to zero or to several vocabulary
entries is refused, not repaired; a merge whose result carries
`tokenizer.ggml.token_type` `control` or `unused` is refused at load; a
residual piece with no vocabulary entry fails the encode with no byte-split
fallback; and token ids are a pure function of the file bytes and the
algorithm, with no hash-order, locale, or clock dependence.

**Refresh rule.** As for the records above: re-derived by review, never by
test, because REF-002/REF-003 bar vendoring the upstream sources to diff
against them. If a de-facto source changes the element form, the precedence
rule, or the application order, this record is updated first and the loader
follows in a separate change — never the other way round.
