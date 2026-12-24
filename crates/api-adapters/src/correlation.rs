//! Correlation-ID propagation (PR-056, RT-API-006, design §5.1/§5.2).
//!
//! Every inference request/response carries `X-Okaki-Correlation-Id`.
//! A client-supplied value is honoured when it matches the accepted
//! shape (1-128 printable ASCII, no whitespace); otherwise a fresh
//! ULID-shaped id is minted. Error envelopes carry the same id so a
//! failure can be traced from client to audit log.

use serde_json::Value;

/// Response header carrying the correlation id.
pub const HEADER: &str = "X-Okaki-Correlation-Id";

/// Accept a client-supplied correlation id only when it is 1-128
/// printable ASCII characters with no whitespace (prevents header
/// injection through a reflected value).
pub fn accept_supplied(value: &str) -> Option<String> {
    if value.is_empty() || value.len() > 128 {
        return None;
    }
    if value.bytes().all(|b| (0x21..=0x7e).contains(&b)) {
        Some(value.to_owned())
    } else {
        None
    }
}

/// Mint a ULID-shaped id from a millisecond timestamp and a random
/// 80-bit tail supplied by the caller (keeps the crate free of a
/// randomness dependency; the handler draws from its CSPRNG).
pub const CROCKFORD32: &[u8; 32] = b"0123456789ABCDEFGHJKMNPQRSTVWXYZ";

pub fn mint(timestamp_ms: u64, randomness: u128) -> String {
    let mut out = String::with_capacity(26);
    let mut remaining = timestamp_ms;
    for _ in 0..10 {
        out.insert(0, CROCKFORD32[(remaining % 32) as usize] as char);
        remaining /= 32;
    }
    let mut remaining = randomness;
    for _ in 0..16 {
        out.push(CROCKFORD32[(remaining % 32) as usize] as char);
        remaining /= 32;
    }
    out
}

/// Resolve the effective correlation id for a request: honour a valid
/// supplied value, else mint one.
pub fn resolve(supplied: Option<&str>, timestamp_ms: u64, randomness: u128) -> String {
    supplied
        .and_then(accept_supplied)
        .unwrap_or_else(|| mint(timestamp_ms, randomness))
}

/// Attach `correlation_id` to a structured error envelope (design
/// §5.1) so client-side failures are traceable.
pub fn with_correlation(mut envelope: Value, correlation_id: &str) -> Value {
    if let Some(error) = envelope.get_mut("error").and_then(Value::as_object_mut) {
        error.insert(
            "correlation_id".to_owned(),
            Value::String(correlation_id.to_owned()),
        );
    }
    envelope
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mint_is_26_crockford_chars() {
        let id = mint(1_700_000_000_000, 0xDEAD_BEEF_CAFE);
        assert_eq!(id.len(), 26);
        assert!(id.bytes().all(|b| CROCKFORD32.contains(&b)));
    }

    #[test]
    fn supplied_id_accepted_only_when_well_formed() {
        assert_eq!(accept_supplied("01J8X9K").as_deref(), Some("01J8X9K"));
        assert!(accept_supplied("has space").is_none());
        assert!(accept_supplied("").is_none());
        assert!(accept_supplied(&"x".repeat(129)).is_none());
    }

    #[test]
    fn envelope_carries_correlation_id() {
        let envelope = serde_json::json!({"error": {"code": "OKK-API-UNSUPPORTED-FIELD"}});
        let stamped = with_correlation(envelope, "01J8X9K");
        assert_eq!(stamped["error"]["correlation_id"], "01J8X9K");
    }
}
