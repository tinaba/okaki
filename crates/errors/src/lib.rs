//! Stable error-code infrastructure for okaki (design §5.1).
//!
//! The authoritative code list lives in `schema/errors.yaml` and is generated
//! into `codes` by `scripts/gen_errors.py` (see PR-004). This crate provides
//! the runtime wrapper types; generated code must never hand-edit them.

pub mod codes;

use thiserror::Error;

/// A stable, append-only error code identifier (e.g. `OKK-SEC-0101`).
///
/// Codes are append-only forever: retiring a code is impossible, so variants
/// must never be reused (design §5.1).
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct ErrorCode(pub &'static str);

impl ErrorCode {
    pub const fn get(self) -> &'static str {
        self.0
    }
}

impl core::fmt::Display for ErrorCode {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        f.write_str(self.0)
    }
}

/// An error carrying a registry code, the user-facing explanation, and the
/// correlation ID for log/audit lookup (design §5.1, OBS-006).
#[derive(Clone, Debug, Error, PartialEq, Eq)]
#[error("{code}: {message}")]
pub struct OkakiError {
    pub code: ErrorCode,
    pub message: String,
    pub correlation_id: Option<String>,
}

impl OkakiError {
    pub fn new(code: ErrorCode, message: impl Into<String>) -> Self {
        Self {
            code,
            message: message.into(),
            correlation_id: None,
        }
    }

    pub fn with_correlation_id(mut self, correlation_id: impl Into<String>) -> Self {
        self.correlation_id = Some(correlation_id.into());
        self
    }
}

/// One registry entry (design §5.1). The table itself is generated from
/// `schema/errors.yaml`; this type is hand-written infrastructure.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ErrorSpec {
    pub code: &'static str,
    pub severity: &'static str,
    pub component: &'static str,
    pub explanation: &'static str,
    pub remediation: &'static str,
    pub kb: &'static str,
    /// HTTP status mapping; 0 means the code is not surfaced over HTTP.
    pub http: i32,
    pub runbook: &'static str,
}

/// Registry lookup by stable code string.
pub fn lookup(code: &str) -> Option<&'static ErrorSpec> {
    codes::REGISTRY.iter().find(|spec| spec.code == code)
}

pub type OkakiResult<T> = Result<T, OkakiError>;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn display_includes_code_and_message() {
        let e = OkakiError::new(ErrorCode(codes::OKK_SEC_0101), "non-loopback bind rejected");
        assert_eq!(e.to_string(), "OKK-SEC-0101: non-loopback bind rejected");
    }

    #[test]
    fn correlation_id_is_optional() {
        let e = OkakiError::new(ErrorCode(codes::OKK_SVC_0102), "second instance")
            .with_correlation_id("abc123");
        assert_eq!(e.correlation_id.as_deref(), Some("abc123"));
    }

    #[test]
    fn registry_lookup_returns_runbook_and_http() {
        let spec = lookup(codes::OKK_SRV_OVERLOADED).expect("code registered");
        assert_eq!(spec.http, 429);
        assert_eq!(spec.kb, "OKK-KB-0009");
        assert!(spec.runbook.starts_with("docs/runbooks/"));
        // runbook-gate: exempt (intentionally unregistered negative-test literal)
        assert_eq!(lookup("OKK-NOPE-9999"), None);
    }

    #[test]
    fn registry_is_consistent_with_all_codes() {
        for code in codes::ALL_CODES {
            assert!(lookup(code).is_some(), "missing spec for {code}");
        }
        assert_eq!(codes::REGISTRY.len(), codes::ALL_CODES.len());
    }
}
