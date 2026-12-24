//! Compatibility-profile adapters for the inference HTTP API
//! (design §5.1, RT-API-001..008).
//!
//! Each profile owns a field table — supported / ignored / rejected —
//! mirroring `docs/api/*.md`. Request validation is fail-closed: any
//! field not listed as supported or ignored is rejected with
//! `OKK-API-UNSUPPORTED-FIELD` (RT-API-005), never silently ignored.
//! Adapters translate validated requests into the vendor-neutral
//! internal request and back; they hold no generation logic.

pub mod anthropic;
pub mod chat;
pub mod chat_adapter;
pub mod conformance;
pub mod correlation;
pub mod internal;
pub mod responses;
pub mod sse;

use serde_json::Value;

pub use errors::codes::OKK_API_UNSUPPORTED_FIELD;

/// One rejected field in a request, with the registry code to report.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FieldRejection {
    pub field: String,
    pub code: &'static str,
}

/// A profile's field classification for a single request key.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FieldClass {
    Supported,
    Ignored,
    Rejected,
}

/// Validate the top-level keys of `request` against `classify`.
///
/// Returns one rejection per rejected/unknown key, sorted by field name
/// for deterministic error output. Nested enforcement (e.g. `n != 1`,
/// multimodal content parts) is the adapter's job, layered on top.
pub fn validate_fields(
    request: &Value,
    classify: impl Fn(&str) -> FieldClass,
) -> Vec<FieldRejection> {
    let Some(object) = request.as_object() else {
        return vec![FieldRejection {
            field: "$".to_owned(),
            code: OKK_API_UNSUPPORTED_FIELD,
        }];
    };
    let mut rejections: Vec<FieldRejection> = object
        .keys()
        .filter(|key| matches!(classify(key), FieldClass::Rejected))
        .map(|key| FieldRejection {
            field: key.clone(),
            code: OKK_API_UNSUPPORTED_FIELD,
        })
        .collect();
    rejections.sort_by(|a, b| a.field.cmp(&b.field));
    rejections
}

/// Build the structured error envelope body for a field rejection
/// (design §5.1): stable code, field-naming message, remediation.
pub fn rejection_envelope(rejection: &FieldRejection) -> Value {
    serde_json::json!({
        "error": {
            "code": rejection.code,
            "message": format!("Unsupported field `{}` for this compatibility profile.", rejection.field),
            "remediation": "Remove the field or use only fields listed as supported in docs/api/."
        }
    })
}
