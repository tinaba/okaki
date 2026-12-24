# Compatibility profile: OpenAI Responses

Endpoint: `POST /v1/responses` (loopback only, design §5.1).
Implements RT-API-002; field tables per RT-API-004; rejection policy
RT-API-005.

**Version tested:** OpenAI Responses API `2025-04-28` shape; conformance
client `crates/api-adapters` harness.

## Field tables

Classification is fail-closed: a field present in a request that is not
listed as supported or ignored is **rejected** with
`OKK-API-UNSUPPORTED-FIELD` (HTTP 400) before any generation.

| Classification | Fields |
|---|---|
| Supported | `model`, `input` (string, or array of `{"role", "content"}` items), `stream`, `temperature`, `top_p`, `max_output_tokens`, `stop`, `tools`, `tool_choice`, `instructions`, `seed` |
| Ignored (accepted, no effect) | `metadata`, `user` |
| Rejected (semantic-changing) | `previous_response_id`, `store`, `background`, `reasoning`, `text.format` other than `{"type": "text"}` / `{"type": "json_object"}`, `truncation`, `parallel_tool_calls`, `service_tier`, `max_tokens` (use `max_output_tokens`) |

## Streaming events

With `stream: true`, SSE events use the Responses event vocabulary:
`response.created`, `response.output_text.delta`,
`response.output_text.done`, `response.completed`, and `response.failed`
with the structured error envelope. `response.completed` carries the
final response object.

## Finish reasons

`status` is `completed` on normal completion, `incomplete` when
`max_output_tokens` is exhausted (with `incomplete_details.reason`
`max_output_tokens`), and `failed` on a generation error.

## Error mappings

Same structured envelope as Chat Completions (design §5.1); unsupported
fields map to `OKK-API-UNSUPPORTED-FIELD` (400), overload to
`OKK-SRV-OVERLOADED` (429).

## Tool-call behaviour

`tools` definitions map onto the internal tool set; a completed
response may contain `function_call` output items. No server-side tool
execution occurs; results return as `function_call_output` input items.
