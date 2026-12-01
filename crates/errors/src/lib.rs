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
}
