//! OpenAI Chat Completions profile (RT-API-001, docs/api/chat-completions.md).

use super::{validate_fields, FieldClass, FieldRejection};
use serde_json::Value;

/// Classify a top-level Chat Completions request field.
pub fn classify_field(field: &str) -> FieldClass {
    match field {
        // `n` is classified supported here; the value rule (only 1) is
        // enforced in validate_request so it is reported exactly once.
        "model" | "messages" | "stream" | "stream_options" | "temperature" | "top_p"
        | "max_tokens" | "stop" | "tools" | "tool_choice" | "response_format" | "seed" | "n" => {
            FieldClass::Supported
        }
        "user" | "metadata" => FieldClass::Ignored,
        // Semantic-changing or unimplemented; the explicit list documents
        // intent, but unknown fields fall through to Rejected (fail-closed).
        _ => FieldClass::Rejected,
    }
}

/// Validate a Chat Completions request's field table (RT-API-004/005),
/// including value-level rules the table alone cannot express:
/// `n` other than 1, named-function `tool_choice`, and multimodal
/// message content.
pub fn validate_request(request: &Value) -> Vec<FieldRejection> {
    let mut rejections = validate_fields(request, classify_field);
    let Some(object) = request.as_object() else {
        return rejections;
    };
    if let Some(n) = object.get("n") {
        if n.as_i64() != Some(1) {
            rejections.push(FieldRejection {
                field: "n".to_owned(),
                code: super::OKK_API_UNSUPPORTED_FIELD,
            });
        }
    }
    if let Some(choice) = object.get("tool_choice") {
        let ok = choice.is_string()
            && matches!(
                choice.as_str(),
                Some("auto") | Some("none") | Some("required")
            );
        if !ok {
            rejections.push(FieldRejection {
                field: "tool_choice".to_owned(),
                code: super::OKK_API_UNSUPPORTED_FIELD,
            });
        }
    }
    if let Some(messages) = object.get("messages").and_then(Value::as_array) {
        for message in messages {
            if let Some(content) = message.get("content") {
                if content.is_array() {
                    rejections.push(FieldRejection {
                        field: "messages[].content".to_owned(),
                        code: super::OKK_API_UNSUPPORTED_FIELD,
                    });
                    break;
                }
            }
        }
    }
    rejections
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn supported_and_ignored_fields_pass() {
        let request = json!({
            "model": "m", "messages": [], "stream": true, "temperature": 0.7,
            "user": "u1", "metadata": {"k": "v"}
        });
        assert!(validate_request(&request).is_empty());
    }

    #[test]
    fn semantic_fields_are_rejected_with_registry_code() {
        let request = json!({
            "model": "m", "messages": [],
            "frequency_penalty": 0.5, "logprobs": true, "n": 2, "surprise": 1
        });
        let rejections = validate_request(&request);
        let fields: Vec<String> = rejections.iter().map(|r| r.field.clone()).collect();
        assert_eq!(
            fields,
            vec!["frequency_penalty", "logprobs", "surprise", "n"]
        );
        assert!(rejections
            .iter()
            .all(|r| r.code == super::super::OKK_API_UNSUPPORTED_FIELD));
    }

    #[test]
    fn named_tool_choice_and_multimodal_content_are_rejected() {
        let request = json!({
            "model": "m",
            "messages": [{"role": "user", "content": [{"type": "text", "text": "hi"}]}],
            "tool_choice": {"type": "function", "function": {"name": "f"}}
        });
        let fields: Vec<String> = validate_request(&request)
            .iter()
            .map(|r| r.field.clone())
            .collect();
        assert!(fields.iter().any(|f| f == "messages[].content"));
        assert!(fields.iter().any(|f| f == "tool_choice"));
    }
}
