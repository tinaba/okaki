# llama.cpp (candidate only)

```yaml
reference_id: llama-cpp
canonical_url: https://github.com/ggml-org/llama.cpp
name: llama.cpp
category: candidate-open-source
reviewed_revision: 713fee7 (default branch HEAD at observation; latest release v1.1.0)
license_at_revision: "MIT (observed via GitHub license detection at 713fee7)"
reviewed_at: 2026-12-01
reviewed_materials:
  - https://github.com/ggml-org/llama.cpp
design_topics:
  - GGUF concept study
  - conformance test vectors (design §162 candidate-only policy)
code_copied: false
identifiers_copied: false
document_text_copied: false
independent_specification_created: true
related_decisions:
  - design §162: llama.cpp is concept-study and conformance-vector material only; no code reuse and no linking in okaki binaries
reviewer: PSE (M0 review)
```

Reuse classification (REF-002/REF-003, design §162): **concept study only, no
code reuse, no linking.** okaki may adopt publicly-documented conformance
vectors from llama.cpp only under a separately reviewed decision; any such
adoption requires the vectors' revision pinned here.
