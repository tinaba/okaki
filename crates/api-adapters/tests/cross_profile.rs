//! Cross-profile conformance (PR-056, RT-API-004/006): tool-call
//! fields are supported by every profile, and semantic-changing
//! fields are rejected by every profile, via the shared harness.

use api_adapters::conformance::{run_suite, ConformanceCase, Expectation};
use api_adapters::{anthropic, chat, responses};
use serde_json::json;

#[test]
fn tool_call_fields_accepted_by_all_profiles() {
    let chat_suite = vec![ConformanceCase {
        name: "chat tools".to_owned(),
        request: json!({
            "model": "m", "messages": [],
            "tools": [{"type": "function", "function": {"name": "f", "parameters": {}}}],
            "tool_choice": "auto"
        }),
        expect: Expectation::Accepted,
    }];
    assert!(run_suite(&chat_suite, chat::validate_request)
        .iter()
        .all(|r| r.passed));

    let responses_suite = vec![ConformanceCase {
        name: "responses tools".to_owned(),
        request: json!({
            "model": "m", "input": "hi",
            "tools": [{"type": "function", "name": "f", "parameters": {}}]
        }),
        expect: Expectation::Accepted,
    }];
    assert!(run_suite(&responses_suite, responses::validate_request)
        .iter()
        .all(|r| r.passed));

    let anthropic_suite = vec![ConformanceCase {
        name: "anthropic tools".to_owned(),
        request: json!({
            "model": "c", "max_tokens": 8, "messages": [],
            "tools": [{"name": "f", "input_schema": {}}],
            "tool_choice": {"type": "any"}
        }),
        expect: Expectation::Accepted,
    }];
    assert!(run_suite(&anthropic_suite, anthropic::validate_request)
        .iter()
        .all(|r| r.passed));
}

#[test]
fn semantic_fields_rejected_by_all_profiles() {
    let cases = [
        (
            "chat",
            json!({"model": "m", "messages": [], "logit_bias": {}}),
            vec!["logit_bias".to_owned()],
        ),
        (
            "responses",
            json!({"model": "m", "input": "hi", "background": true}),
            vec!["background".to_owned()],
        ),
        (
            "anthropic",
            json!({"model": "c", "max_tokens": 8, "messages": [], "mcp_servers": []}),
            vec!["mcp_servers".to_owned()],
        ),
    ];
    for (profile, request, fields) in cases {
        let rejected = match profile {
            "chat" => chat::validate_request(&request),
            "responses" => responses::validate_request(&request),
            _ => anthropic::validate_request(&request),
        };
        let got: Vec<String> = rejected.iter().map(|r| r.field.clone()).collect();
        assert_eq!(got, fields, "{profile}");
    }
}
