//! OpenAI Responses profile (PR-054, RT-API-002, docs/api/responses.md).

use super::internal::{InternalMessage, InternalRequest};
use super::{validate_fields, FieldClass, FieldRejection};
use serde_json::Value;

pub fn classify_field(field: &str) -> FieldClass {
    match field {
        "model" | "input" | "stream" | "temperature" | "top_p" | "max_output_tokens" | "stop"
        | "tools" | "tool_choice" | "instructions" | "seed" | "text" => FieldClass::Supported,
        "metadata" | "user" => FieldClass::Ignored,
        _ => FieldClass::Rejected,
    }
}

pub fn validate_request(request: &Value) -> Vec<FieldRejection> {
    let mut rejections = validate_fields(request, classify_field);
    if let Some(text) = request.get("text").and_then(|t| t.get("format")) {
        let ok = matches!(
            text.get("type").and_then(Value::as_str),
            Some("text") | Some("json_object")
        );
        if !ok {
            rejections.push(FieldRejection {
                field: "text.format".to_owned(),
                code: super::OKK_API_UNSUPPORTED_FIELD,
            });
        }
    }
    rejections
}

/// Translate a validated Responses request into the internal request.
/// `instructions` becomes a leading system message; a string `input`
/// becomes a single user message.
pub fn to_internal(request: &Value) -> Result<InternalRequest, Vec<FieldRejection>> {
    let rejections = validate_request(request);
    if !rejections.is_empty() {
        return Err(rejections);
    }
    let object = request.as_object().cloned().unwrap_or_default();
    let mut messages = Vec::new();
    if let Some(instructions) = object.get("instructions").and_then(Value::as_str) {
        messages.push(InternalMessage {
            role: "system".to_owned(),
            content: instructions.to_owned(),
        });
    }
    match object.get("input") {
        Some(Value::String(text)) => messages.push(InternalMessage {
            role: "user".to_owned(),
            content: text.clone(),
        }),
        Some(Value::Array(items)) => {
            for item in items {
                if let (Some(role), Some(content)) = (
                    item.get("role").and_then(Value::as_str),
                    item.get("content").and_then(Value::as_str),
                ) {
                    messages.push(InternalMessage {
                        role: role.to_owned(),
                        content: content.to_owned(),
                    });
                }
            }
        }
        _ => {}
    }
    Ok(InternalRequest {
        model: object
            .get("model")
            .and_then(Value::as_str)
            .unwrap_or_default()
            .to_owned(),
        messages,
        temperature: object.get("temperature").and_then(Value::as_f64),
        top_p: object.get("top_p").and_then(Value::as_f64),
        max_tokens: object
            .get("max_output_tokens")
            .and_then(Value::as_u64)
            .map(|v| v as u32),
        stop: Vec::new(),
        seed: object.get("seed").and_then(Value::as_u64),
    })
}

/// Shape a completed internal completion as a Responses object.
pub fn from_internal(
    id: &str,
    created: u64,
    model: &str,
    completion: &super::internal::InternalCompletion,
) -> Value {
    use serde_json::json;
    json!({
        "id": id, "object": "response", "created_at": created, "model": model,
        "status": if completion.finish_reason == super::internal::FinishReason::Length {
            "incomplete"
        } else {
            "completed"
        },
        "output": [{
            "type": "message", "role": "assistant",
            "content": [{"type": "output_text", "text": completion.content}]
        }],
        "usage": {
            "input_tokens": completion.prompt_tokens,
            "output_tokens": completion.completion_tokens,
            "total_tokens": completion.prompt_tokens + completion.completion_tokens
        }
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn string_input_and_instructions_translate() {
        let request = json!({"model": "m", "instructions": "be brief", "input": "hi", "max_output_tokens": 16});
        let internal = to_internal(&request).unwrap();
        assert_eq!(internal.messages.len(), 2);
        assert_eq!(internal.messages[0].role, "system");
        assert_eq!(internal.max_tokens, Some(16));
    }

    #[test]
    fn stateful_and_reasoning_fields_rejected() {
        let request = json!({"model": "m", "input": "hi", "previous_response_id": "resp_1", "reasoning": {"effort": "high"}, "max_tokens": 4});
        let fields: Vec<String> = validate_request(&request)
            .iter()
            .map(|r| r.field.clone())
            .collect();
        assert!(fields.contains(&"previous_response_id".to_owned()));
        assert!(fields.contains(&"reasoning".to_owned()));
        assert!(fields.contains(&"max_tokens".to_owned()));
    }

    #[test]
    fn unsupported_text_format_rejected() {
        let request =
            json!({"model": "m", "input": "hi", "text": {"format": {"type": "json_schema"}}});
        assert!(validate_request(&request)
            .iter()
            .any(|r| r.field == "text.format"));
    }
}
