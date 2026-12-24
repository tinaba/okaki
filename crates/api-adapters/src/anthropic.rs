//! Anthropic Messages profile (PR-055, RT-API-003,
//! docs/api/anthropic-messages.md).

use super::internal::{InternalMessage, InternalRequest};
use super::{validate_fields, FieldClass, FieldRejection};
use serde_json::Value;

pub fn classify_field(field: &str) -> FieldClass {
    match field {
        "model" | "messages" | "system" | "stream" | "temperature" | "top_p" | "top_k"
        | "max_tokens" | "stop_sequences" | "tools" | "tool_choice" | "metadata"
        | "output_format" => FieldClass::Supported,
        _ => FieldClass::Rejected,
    }
}

pub fn validate_request(request: &Value) -> Vec<FieldRejection> {
    let mut rejections = validate_fields(request, classify_field);
    let Some(object) = request.as_object() else {
        return rejections;
    };
    if object.get("max_tokens").and_then(Value::as_u64).is_none() {
        rejections.push(FieldRejection {
            field: "max_tokens".to_owned(),
            code: super::OKK_API_UNSUPPORTED_FIELD,
        });
    }
    if let Some(choice) = object.get("tool_choice") {
        let ok = matches!(
            choice.get("type").and_then(Value::as_str),
            Some("auto") | Some("any") | Some("none")
        );
        if !ok {
            rejections.push(FieldRejection {
                field: "tool_choice".to_owned(),
                code: super::OKK_API_UNSUPPORTED_FIELD,
            });
        }
    }
    if let Some(format) = object.get("output_format") {
        if format.get("type").and_then(Value::as_str) != Some("json_object") {
            rejections.push(FieldRejection {
                field: "output_format".to_owned(),
                code: super::OKK_API_UNSUPPORTED_FIELD,
            });
        }
    }
    rejections
}

/// Extract plain text from a Messages `content` value: a string, or an
/// array of `{"type": "text", "text": ...}` blocks joined by newlines.
fn content_text(content: &Value) -> String {
    match content {
        Value::String(text) => text.clone(),
        Value::Array(blocks) => blocks
            .iter()
            .filter(|b| b.get("type").and_then(Value::as_str) == Some("text"))
            .filter_map(|b| b.get("text").and_then(Value::as_str))
            .collect::<Vec<_>>()
            .join("\n"),
        _ => String::new(),
    }
}

pub fn to_internal(request: &Value) -> Result<InternalRequest, Vec<FieldRejection>> {
    let rejections = validate_request(request);
    if !rejections.is_empty() {
        return Err(rejections);
    }
    let object = request.as_object().cloned().unwrap_or_default();
    let mut messages = Vec::new();
    if let Some(system) = object.get("system") {
        messages.push(InternalMessage {
            role: "system".to_owned(),
            content: content_text(system),
        });
    }
    if let Some(items) = object.get("messages").and_then(Value::as_array) {
        for item in items {
            messages.push(InternalMessage {
                role: item
                    .get("role")
                    .and_then(Value::as_str)
                    .unwrap_or_default()
                    .to_owned(),
                content: item.get("content").map(content_text).unwrap_or_default(),
            });
        }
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
            .get("max_tokens")
            .and_then(Value::as_u64)
            .map(|v| v as u32),
        stop: object
            .get("stop_sequences")
            .and_then(Value::as_array)
            .map(|a| {
                a.iter()
                    .filter_map(Value::as_str)
                    .map(str::to_owned)
                    .collect()
            })
            .unwrap_or_default(),
        seed: None,
    })
}

/// Map an internal finish reason onto the Messages `stop_reason`.
pub fn stop_reason(reason: &super::internal::FinishReason) -> &'static str {
    use super::internal::FinishReason;
    match reason {
        FinishReason::Stop => "end_turn",
        FinishReason::Length => "max_tokens",
        FinishReason::ToolCalls => "tool_use",
        FinishReason::ContentFilter => "end_turn",
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn system_and_block_content_translate() {
        let request = json!({
            "model": "claude", "max_tokens": 64,
            "system": "be brief",
            "messages": [{"role": "user", "content": [{"type": "text", "text": "hi"}]}]
        });
        let internal = to_internal(&request).unwrap();
        assert_eq!(internal.messages[0].role, "system");
        assert_eq!(internal.messages[1].content, "hi");
        assert_eq!(internal.max_tokens, Some(64));
    }

    #[test]
    fn missing_max_tokens_and_thinking_rejected() {
        let request = json!({"model": "c", "messages": [], "thinking": {"type": "enabled"}});
        let fields: Vec<String> = validate_request(&request)
            .iter()
            .map(|r| r.field.clone())
            .collect();
        assert!(fields.contains(&"max_tokens".to_owned()));
        assert!(fields.contains(&"thinking".to_owned()));
    }

    #[test]
    fn named_tool_choice_rejected() {
        let request = json!({"model": "c", "max_tokens": 8, "messages": [], "tool_choice": {"type": "tool", "name": "f"}});
        assert!(validate_request(&request)
            .iter()
            .any(|r| r.field == "tool_choice"));
    }
}
