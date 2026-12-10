# Reference Records (REF-004…REF-006)

Every reference that informs an implementation decision has a Reference Record
here, in the exact shape of `docs/requirements.md` Appendix A.1. Records for
planned runtime libraries use the Appendix A.2 Runtime Library Record shape in
[runtime-libraries.md](runtime-libraries.md) (design Appendix B).

Rules enforced by these records:

- **REF-005:** a reference is never labeled MIT/permissive/compatible/reusable
  until the exact URL, revision, and license text are verified against the
  recorded revision. Records state *observed* license text and its observation
  date; a legal review is still required before redistribution.
- **REF-006:** candidate references without a complete Record cannot be used
  to approve implementation or release decisions.
- No code, identifiers, or document text is copied from referenced projects
  (REF-002); design rests on this project's own independent specifications
  (REF-003).

| Record | Category | Use in okaki |
|---|---|---|
| [gguf-spec.md](gguf-spec.md) | standard | loader/tokenizer independent implementation |
| [jinja-spec.md](jinja-spec.md) | standard | chat-template subset definition (design §7.3) |
| [llama-cpp.md](llama-cpp.md) | candidate-open-source | concept study + conformance vectors only |
| [conformance-vectors.md](conformance-vectors.md) | derived-record | conformance corpus sourcing, licence dispositions (A-5) |
| [ggml.md](ggml.md) | candidate-open-source | concept study only, no linking |
| [openai-api.md](openai-api.md) | standard | OpenAI compatibility profiles (design §5.1) |
| [anthropic-api.md](anthropic-api.md) | standard | Anthropic compatibility profiles (design §5.1) |
| [leptos.md](leptos.md) | candidate-open-source | web console framework evaluation (OD-1) |
| [dioxus.md](dioxus.md) | candidate-open-source | web console framework evaluation (OD-1) |
| [trunk.md](trunk.md) | candidate-open-source | web console build tool evaluation (OD-1) |
| [runtime-libraries.md](runtime-libraries.md) | runtime | axum/tokio/tonic/rusqlite/RustCrypto/gRPC/protobuf (OSS-004) |
