//! SSE streaming for Chat Completions (PR-053, RT-API-004).
//!
//! Pure event builders so the byte stream is testable without a server:
//! the first chunk carries the assistant role, subsequent chunks carry
//! content deltas, a terminal chunk carries `finish_reason`, an
//! optional usage chunk precedes `data: [DONE]` when
//! `stream_options.include_usage` is set.

use super::internal::FinishReason;
use serde_json::{json, Value};

/// Build one SSE `data:` frame from a JSON payload.
pub fn frame(payload: &Value) -> String {
    format!("data: {payload}\n\n")
}

/// The stream terminator frame.
pub fn done_frame() -> &'static str {
    "data: [DONE]\n\n"
}

/// First streaming chunk: declares the assistant role.
pub fn role_chunk(id: &str, created: u64, model: &str) -> String {
    frame(&json!({
        "id": id, "object": "chat.completion.chunk", "created": created, "model": model,
        "choices": [{"index": 0, "delta": {"role": "assistant"}, "finish_reason": Value::Null}]
    }))
}

/// Content-delta chunk.
pub fn delta_chunk(id: &str, created: u64, model: &str, content: &str) -> String {
    frame(&json!({
        "id": id, "object": "chat.completion.chunk", "created": created, "model": model,
        "choices": [{"index": 0, "delta": {"content": content}, "finish_reason": Value::Null}]
    }))
}

/// Terminal chunk carrying `finish_reason`.
pub fn finish_chunk(id: &str, created: u64, model: &str, reason: FinishReason) -> String {
    frame(&json!({
        "id": id, "object": "chat.completion.chunk", "created": created, "model": model,
        "choices": [{"index": 0, "delta": {}, "finish_reason": FinishReason::as_str(&reason)}]
    }))
}

/// Terminal usage chunk (empty choices), emitted only when
/// `stream_options.include_usage` was requested.
pub fn usage_chunk(id: &str, created: u64, model: &str, prompt: u32, completion: u32) -> String {
    frame(&json!({
        "id": id, "object": "chat.completion.chunk", "created": created, "model": model,
        "choices": [],
        "usage": {"prompt_tokens": prompt, "completion_tokens": completion, "total_tokens": prompt + completion}
    }))
}

/// Parameters for assembling a complete Chat Completions stream.
#[derive(Clone, Debug)]
pub struct StreamSpec<'a> {
    pub id: &'a str,
    pub created: u64,
    pub model: &'a str,
    pub deltas: &'a [&'a str],
    pub reason: FinishReason,
    pub include_usage: bool,
    pub prompt_tokens: u32,
    pub completion_tokens: u32,
}

/// Assemble a complete stream from content deltas: role chunk, one
/// delta per fragment, finish chunk, optional usage chunk, `[DONE]`.
pub fn assemble(spec: &StreamSpec) -> String {
    let mut out = String::from(&role_chunk(spec.id, spec.created, spec.model));
    for delta in spec.deltas {
        out.push_str(&delta_chunk(spec.id, spec.created, spec.model, delta));
    }
    out.push_str(&finish_chunk(
        spec.id,
        spec.created,
        spec.model,
        spec.reason,
    ));
    if spec.include_usage {
        out.push_str(&usage_chunk(
            spec.id,
            spec.created,
            spec.model,
            spec.prompt_tokens,
            spec.completion_tokens,
        ));
    }
    out.push_str(done_frame());
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn stream_shape_role_deltas_finish_done() {
        let spec = StreamSpec {
            id: "id1",
            created: 7,
            model: "m",
            deltas: &["hel", "lo"],
            reason: FinishReason::Stop,
            include_usage: false,
            prompt_tokens: 1,
            completion_tokens: 2,
        };
        let stream = assemble(&spec);
        let frames: Vec<&str> = stream.split("\n\n").filter(|f| !f.is_empty()).collect();
        assert_eq!(frames.len(), 5);
        assert!(frames[0].contains(r#""role":"assistant""#));
        assert!(frames[1].contains(r#""content":"hel""#));
        assert!(frames[3].contains(r#""finish_reason":"stop""#));
        assert_eq!(frames[4], "data: [DONE]");
    }

    #[test]
    fn usage_chunk_only_when_requested_and_before_done() {
        let base = StreamSpec {
            id: "id1",
            created: 7,
            model: "m",
            deltas: &["x"],
            reason: FinishReason::Length,
            prompt_tokens: 3,
            completion_tokens: 4,
            include_usage: true,
        };
        let with = assemble(&base);
        assert!(with.contains(r#""total_tokens":7"#));
        assert!(with.find(r#""total_tokens""#).unwrap() < with.find("[DONE]").unwrap());
        let without = StreamSpec {
            include_usage: false,
            ..base
        };
        assert!(!assemble(&without).contains("usage"));
    }
}
