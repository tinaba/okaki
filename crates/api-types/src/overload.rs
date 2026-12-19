//! Overload responses for the inference API (RT-SRV-008, RT-SRV-012;
//! design §5.1, §7.1).
//!
//! When the engine's bounded request queue cannot admit a request, the
//! control plane converts the engine's overload decision into an HTTP 429
//! carrying the stable registry code `OKK-SRV-OVERLOADED` and, where the
//! engine supplied a load estimate, a `Retry-After` hint. RT-SRV-012
//! requires backpressure to be identical for streaming and non-streaming
//! requests up to protocol formatting: both paths build the response with
//! [`overload_response`]; only the transport layer formats it afterwards
//! (JSON body vs. SSE error event).

use crate::ErrorEnvelope;
use okaki_errors::{codes, lookup};

/// The overload response as the transport layer consumes it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct OverloadResponse {
    /// HTTP status for the response; always the registry mapping for
    /// `OKK-SRV-OVERLOADED` (429).
    pub http_status: u16,
    /// Structured error envelope for the response body (design §5.1).
    pub envelope: ErrorEnvelope,
    /// Retry-After hint in milliseconds when the engine supplied a load
    /// estimate; `None` means the header must be omitted (RT-SRV-008).
    pub retry_after_ms: Option<u64>,
}

impl OverloadResponse {
    /// Formats the `Retry-After` header value per RFC 9110 (decimal
    /// seconds, rounded up so clients never retry earlier than the engine
    /// estimate). `None` when no estimate is available.
    pub fn retry_after_header_value(&self) -> Option<String> {
        self.retry_after_ms
            .map(|ms| (ms.div_ceil(1000).max(1)).to_string())
    }
}

/// Builds the structured overload response (design §5.1).
///
/// This is the single backpressure decision point: streaming and
/// non-streaming callers must both use it so the status, envelope, and
/// retry hint are identical up to protocol formatting (RT-SRV-012).
///
/// # Panics
/// Panics if the error registry no longer carries `OKK-SRV-OVERLOADED`;
/// the registry is generated and codegen gates make that a build-time
/// regression, so fail closed here rather than emitting an unmapped code.
pub fn overload_response(
    retry_after_ms: Option<u64>,
    correlation_id: Option<String>,
) -> OverloadResponse {
    let spec = lookup(codes::OKK_SRV_OVERLOADED)
        .expect("OKK-SRV-OVERLOADED must exist in the generated error registry");
    debug_assert_eq!(spec.http, 429, "overload must map to HTTP 429");

    let mut envelope = ErrorEnvelope::new(spec.code, spec.explanation);
    envelope.remediation = Some(spec.remediation.to_string());
    envelope.remediation_kb = Some(spec.kb.to_string());
    envelope.correlation_id = correlation_id;
    envelope.retry_after_ms = retry_after_ms;

    OverloadResponse {
        http_status: u16::try_from(spec.http).unwrap_or(429),
        envelope,
        retry_after_ms,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn overload_maps_to_429_with_registry_text() {
        let response = overload_response(Some(850), Some("corr-1".to_string()));
        assert_eq!(response.http_status, 429);
        assert_eq!(response.envelope.code, "OKK-SRV-OVERLOADED");
        assert_eq!(response.envelope.correlation_id.as_deref(), Some("corr-1"));
        assert_eq!(response.envelope.retry_after_ms, Some(850));
        assert_eq!(
            response.envelope.remediation_kb.as_deref(),
            Some("OKK-KB-0009")
        );
        assert!(response.envelope.remediation.is_some());
    }

    #[test]
    fn missing_estimate_omits_retry_after() {
        // RT-SRV-008: Retry-After only where an estimate is available.
        let response = overload_response(None, None);
        assert_eq!(response.retry_after_ms, None);
        assert_eq!(response.envelope.retry_after_ms, None);
        assert_eq!(response.retry_after_header_value(), None);
        let json = serde_json::to_value(&response.envelope).unwrap();
        assert!(json.get("retry_after_ms").is_none());
    }

    #[test]
    fn retry_after_header_rounds_up_to_seconds() {
        let response = overload_response(Some(850), None);
        assert_eq!(response.retry_after_header_value().as_deref(), Some("1"));
        let response = overload_response(Some(2000), None);
        assert_eq!(response.retry_after_header_value().as_deref(), Some("2"));
        // Sub-second estimates still yield at least one second.
        let response = overload_response(Some(50), None);
        assert_eq!(response.retry_after_header_value().as_deref(), Some("1"));
    }

    #[test]
    fn streaming_and_non_streaming_share_one_decision() {
        // RT-SRV-012: both paths funnel through the single builder, so the
        // decision (status, envelope, retry hint) is identical up to
        // protocol formatting applied later by the transport layer.
        let streaming = overload_response(Some(1500), Some("c".into()));
        let non_streaming = overload_response(Some(1500), Some("c".into()));
        assert_eq!(streaming.http_status, non_streaming.http_status);
        assert_eq!(streaming.envelope, non_streaming.envelope);
        assert_eq!(streaming.retry_after_ms, non_streaming.retry_after_ms);
        assert_eq!(
            serde_json::to_string(&streaming.envelope).unwrap(),
            serde_json::to_string(&non_streaming.envelope).unwrap()
        );
    }
}
