# Compatibility profile: OpenAI Chat Completions

Endpoint: `POST /v1/chat/completions` (loopback only, design §5.1).
Implements RT-API-001; field tables per RT-API-004; rejection policy
RT-API-005.

**Version tested:** OpenAI API spec `2025-04-28` shape; conformance client
`crates/api-adapters` harness (`conformance` module). Client SDK versions
pinned in the harness test fixtures when an SDK is used for a live run;
until then the harness asserts the profile tables themselves.

## Field tables

Classification is fail-closed: a field present in a request that is not
listed as supported or ignored is **rejected** with
`OKK-API-UNSUPPORTED-FIELD` (HTTP 400) before any generation.

| Classification | Fields |
|---|---|
| Supported | `model`, `messages`, `stream`, `stream_options.include_usage`, `temperature`, `top_p`, `max_tokens`, `stop`, `tools`, `tool_choice`, `response_format` (bounded subset: `{"type": "text"}` and `{"type": "json_object"}`), `seed` |
| Ignored (accepted, no effect) | `user`, `metadata` |
| Rejected (semantic-changing) | `frequency_penalty`, `presence_penalty`, `logit_bias`, `logprobs`, `top_logprobs`, `n` (values other than `1`), `functions`, `function_call`, `parallel_tool_calls`, `modalities`, `audio`, `reasoning_effort`, `max_completion_tokens` (use `max_tokens`), `store`, `previous_response_id`, `service_tier` |

`messages` entries support `role` (`system` / `user` / `assistant` /
`tool`) and `content` as a plain string, plus `tool_calls` / `tool_call_id`
on assistant/tool entries. Multimodal content parts are rejected.

## Streaming events

With `stream: true`, the response is SSE: one `data:` event per delta
(`choices[].delta` with `role` on the first chunk, `content` /
`tool_calls` fragments thereafter), a final chunk with `finish_reason`,
then `data: [DONE]`. `stream_options.include_usage` adds a terminal usage
chunk before `[DONE]`.

## Finish reasons

| Profile value | Meaning |
|---|---|
| `stop` | EOS or a `stop` string matched |
| `length` | `max_tokens` exhausted |
| `tool_calls` | Assistant emitted a tool call |
| `content_filter` | Quality/constrained-decode gate refused the continuation (no partial content is emitted) |

## Error mappings

All errors use the structured envelope (design §5.1) with a stable
`OKK-*` code, `correlation_id`, and `remediation_kb`. Unsupported fields
map to `OKK-API-UNSUPPORTED-FIELD` (400); overload to
`OKK-SRV-OVERLOADED` (429, `retry_after_ms`); model not loaded to
`OKK-MDL-*` codes as raised by the registry.

## Tool-call behaviour

`tools` + `tool_choice: "auto"` (default) or `"required"`: the model may
emit `tool_calls` in assistant messages; `finish_reason` is `tool_calls`.
`tool_choice` naming a specific function is rejected (not yet implemented).
Client tool results return as `role: "tool"` messages with `tool_call_id`.
No server-side tool execution occurs.
