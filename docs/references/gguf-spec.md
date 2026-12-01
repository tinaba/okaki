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
code_copied: false
identifiers_copied: false
document_text_copied: false
independent_specification_created: true
related_decisions:
  - M3 model ingest (loader/tokenizer, independent implementation per REF-002/REF-003)
reviewer: PSE (M0 review)
```

Note (REF-005 observation basis): license text observed through the GitHub
license-detection API on the repository hosting the spec; not a per-document
legal determination. okaki's own GGUF handling is specified independently in
this repository's design; no code or document text is copied.
