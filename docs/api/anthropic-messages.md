# Compatibility profile: Anthropic Messages

Endpoint: `POST /v1/messages` (loopback only, design §5.1).
Implements RT-API-003; field tables per RT-API-004; rejection policy
RT-API-005.

**Version tested:** Anthropic Messages API `2025-05-14` shape;
conformance client `crates/api-adapters` harness.

## Field tables

Classification is fail-closed: a field present in a request that is not
listed as supported or ignored is **rejected** with
`OKK-API-UNSUPPORTED-FIELD` (HTTP 400) before any generation.

| Classification | Fields |
|---|---|
| Supported | `model`, `messages` (`role` `user`/`assistant`, string or text-block `content`), `system`, `stream`, `temperature`, `top_p`, `top_k`, `max_tokens` (required), `stop_sequences`, `tools`, `tool_choice` (`auto`/`any`/`none`), `metadata` (user_id only) |
| Ignored (accepted, no effect) | none — unknown fields are rejected |
| Rejected (semantic-changing) | `thinking`, `context_management`, `mcp_servers`, `tool_choice` naming a specific tool, `output_format` other than `{"type": "json_object"}` |

## Streaming events

With `stream: true`, SSE events use the Messages vocabulary:
`message_start`, `content_block_start`, `content_block_delta`
(`text_delta` / `input_json_delta`), `content_block_stop`,
`message_delta` (with `stop_reason`), `message_stop`. Error events use
`{"type": "error", "error": {...}}`.

## Finish reasons

`stop_reason` maps: `end_turn` (EOS / stop sequence), `max_tokens`,
`tool_use` (tool call emitted), `stop_sequence` (a `stop_sequences`
entry matched).

## Error mappings

Same structured envelope as the other profiles (design §5.1) — stable
`OKK-*` code, `correlation_id`, `remediation_kb`. Unsupported fields
map to `OKK-API-UNSUPPORTED-FIELD` (400), overload to
`OKK-SRV-OVERLOADED` (429). Anthropic-shaped `type: "error"` bodies
are not emitted; the envelope is the single error surface (design §5.1).

## Tool-call behaviour

`tools` definitions map onto the internal tool set; tool calls surface
as `tool_use` content blocks with `stop_reason: "tool_use"`. Results
return as `tool_result` blocks. No server-side tool execution occurs.
