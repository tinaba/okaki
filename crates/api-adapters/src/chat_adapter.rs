//! Chat Completions adapter (PR-052, RT-API-005, design §5.1): field
//! enforcement on the way in, internal-request translation, and
//! non-streaming response shaping on the way out.

use super::chat::validate_request;
use super::internal::{FinishReason, InternalCompletion, InternalMessage, InternalRequest};
use super::FieldRejection;
use serde_json::{json, Value};

/// Translate a validated Chat Completions request into the internal
/// request. Field validation runs first: any rejection short-circuits
/// before translation, so a semantic-changing field can never reach
/// generation (RT-API-005).
pub fn to_internal(request: &Value) -> Result<InternalRequest, Vec<FieldRejection>> {
    let rejections = validate_request(request);
    if !rejections.is_empty() {
        return Err(rejections);
    }
    let object = request.as_object().ok_or_else(|| {
        vec![FieldRejection {
            field: "$".to_owned(),
            code: super::OKK_API_UNSUPPORTED_FIELD,
        }]
    })?;
    let model = object
        .get("model")
        .and_then(Value::as_str)
        .unwrap_or_default()
        .to_owned();
    let messages = object
        .get("messages")
        .and_then(Value::as_array)
        .map(|items| {
            items
                .iter()
                .map(|item| InternalMessage {
                    role: item
                        .get("role")
                        .and_then(Value::as_str)
                        .unwrap_or_default()
                        .to_owned(),
                    content: item
                        .get("content")
                        .and_then(Value::as_str)
                        .unwrap_or_default()
                        .to_owned(),
                })
                .collect()
        })
        .unwrap_or_default();
    let stop = object
        .get("stop")
        .and_then(|v| {
            v.as_str().map(|s| vec![s.to_owned()]).or_else(|| {
                v.as_array().map(|a| {
                    a.iter()
                        .filter_map(Value::as_str)
                        .map(str::to_owned)
                        .collect()
                })
            })
        })
        .unwrap_or_default();
    Ok(InternalRequest {
        model,
        messages,
        temperature: object.get("temperature").and_then(Value::as_f64),
        top_p: object.get("top_p").and_then(Value::as_f64),
        max_tokens: object
            .get("max_tokens")
            .and_then(Value::as_u64)
            .map(|v| v as u32),
        stop,
        seed: object.get("seed").and_then(Value::as_u64),
    })
}

/// Shape an internal completion as a non-streaming Chat Completions
/// response (usage included; `id`/`created` are caller-supplied so the
/// adapter stays deterministic and testable).
pub fn from_internal(
    id: &str,
    created: u64,
    request_model: &str,
    completion: &InternalCompletion,
) -> Value {
    json!({
        "id": id,
        "object": "chat.completion",
        "created": created,
        "model": request_model,
        "choices": [{
            "index": 0,
            "message": {"role": "assistant", "content": completion.content},
            "finish_reason": FinishReason::as_str(&completion.finish_reason),
        }],
        "usage": {
            "prompt_tokens": completion.prompt_tokens,
            "completion_tokens": completion.completion_tokens,
            "total_tokens": completion.prompt_tokens + completion.completion_tokens,
        }
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn translates_supported_fields_and_drops_ignored() {
        let request = json!({
            "model": "qwen",
            "messages": [{"role": "user", "content": "hi"}],
            "temperature": 0.5, "max_tokens": 32, "stop": ["\n", "END"],
            "user": "u1", "metadata": {"x": 1}
        });
        let internal = to_internal(&request).unwrap();
        assert_eq!(internal.model, "qwen");
        assert_eq!(internal.messages.len(), 1);
        assert_eq!(internal.temperature, Some(0.5));
        assert_eq!(internal.max_tokens, Some(32));
        assert_eq!(internal.stop, vec!["\n".to_owned(), "END".to_owned()]);
    }

    #[test]
    fn semantic_field_blocks_translation() {
        let request = json!({
            "model": "qwen", "messages": [], "presence_penalty": 1.0
        });
        assert!(to_internal(&request).is_err());
    }

    #[test]
    fn shapes_response_with_finish_reason_and_usage() {
        let completion = InternalCompletion {
            content: "hello".to_owned(),
            finish_reason: FinishReason::Length,
            prompt_tokens: 3,
            completion_tokens: 7,
        };
        let response = from_internal("chatcmpl-1", 42, "qwen", &completion);
        assert_eq!(response["choices"][0]["finish_reason"], "length");
        assert_eq!(response["usage"]["total_tokens"], 10);
        assert_eq!(response["choices"][0]["message"]["content"], "hello");
    }
}
