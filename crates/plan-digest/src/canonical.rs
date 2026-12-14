//! Canonical JSON encoding and SHA-256 digests.
//!
//! Normative rules: `docs/canonical-json.md` §1. Digest rendering: SHA-256
//! over the canonical bytes, 64 lowercase hex characters, no prefix.

use serde_json::{Number, Value};
use sha2::{Digest, Sha256};

/// Encode a JSON value as its canonical bytes (docs/canonical-json.md §1).
///
/// The canonical form carries no insignificant whitespace, sorts object keys
/// by Unicode code point order, preserves array order, escapes strings
/// minimally (§1 rule 4), and formats numbers per §1 rule 6: integers as
/// exact decimal digits, floating-point values as the shortest round-trip
/// decimal without exponent notation.
pub fn canonical_json(value: &Value) -> Vec<u8> {
    let mut out = Vec::new();
    write_value(&mut out, value);
    out
}

/// SHA-256 hex digest (64 lowercase characters) of the canonical encoding
/// of `value`.
pub fn canonical_digest(value: &Value) -> String {
    let digest = Sha256::digest(canonical_json(value));
    out_hex(&digest)
}

/// Parse `text` as JSON and return its canonical bytes.
///
/// Parse failures — malformed JSON, non-finite numbers, lone surrogates —
/// are returned to the caller; canonicalization never substitutes a lossy
/// value (fail-closed, docs/canonical-json.md §1 rules 5–6).
pub fn canonical_json_from_str(text: &str) -> Result<Vec<u8>, serde_json::Error> {
    let value: Value = serde_json::from_str(text)?;
    Ok(canonical_json(&value))
}

/// SHA-256 hex rendering shared by every okaki digest surface.
pub(crate) fn out_hex(digest: &[u8]) -> String {
    digest.iter().map(|byte| format!("{byte:02x}")).collect()
}

fn write_value(out: &mut Vec<u8>, value: &Value) {
    match value {
        Value::Null => out.extend_from_slice(b"null"),
        Value::Bool(true) => out.extend_from_slice(b"true"),
        Value::Bool(false) => out.extend_from_slice(b"false"),
        Value::Number(number) => write_number(out, number),
        Value::String(text) => write_string(out, text),
        Value::Array(items) => {
            out.push(b'[');
            for (index, item) in items.iter().enumerate() {
                if index > 0 {
                    out.push(b',');
                }
                write_value(out, item);
            }
            out.push(b']');
        }
        Value::Object(map) => {
            out.push(b'{');
            // `String: Ord` is byte-lexicographic on UTF-8, which equals
            // Unicode code point order (docs/canonical-json.md §1 rule 2).
            let mut entries: Vec<(&String, &Value)> = map.iter().collect();
            entries.sort_unstable_by(|a, b| a.0.cmp(b.0));
            for (index, (key, value)) in entries.iter().enumerate() {
                if index > 0 {
                    out.push(b',');
                }
                write_string(out, key);
                out.push(b':');
                write_value(out, value);
            }
            out.push(b'}');
        }
    }
}

fn write_number(out: &mut Vec<u8>, number: &Number) {
    if let Some(int) = number.as_i64() {
        out.extend_from_slice(int.to_string().as_bytes());
    } else if let Some(uint) = number.as_u64() {
        out.extend_from_slice(uint.to_string().as_bytes());
    } else if let Some(float) = number.as_f64() {
        // Rust `f64::to_string` is the shortest round-trip decimal without
        // exponent notation (docs/canonical-json.md §1 rule 6).
        out.extend_from_slice(float.to_string().as_bytes());
    } else {
        // Unreachable for `serde_json::Number`, which is always i64, u64,
        // or f64; keep output valid JSON if that ever changes.
        out.extend_from_slice(number.to_string().as_bytes());
    }
}

fn write_string(out: &mut Vec<u8>, text: &str) {
    out.push(b'"');
    for ch in text.chars() {
        match ch {
            '"' => out.extend_from_slice(b"\\\""),
            '\\' => out.extend_from_slice(b"\\\\"),
            '\u{8}' => out.extend_from_slice(b"\\b"),
            '\t' => out.extend_from_slice(b"\\t"),
            '\n' => out.extend_from_slice(b"\\n"),
            '\u{c}' => out.extend_from_slice(b"\\f"),
            '\r' => out.extend_from_slice(b"\\r"),
            ch if (ch as u32) < 0x20 => {
                out.extend_from_slice(format!("\\u{:04x}", ch as u32).as_bytes());
            }
            ch => {
                let mut buf = [0u8; 4];
                out.extend_from_slice(ch.encode_utf8(&mut buf).as_bytes());
            }
        }
    }
    out.push(b'"');
}

#[cfg(test)]
mod tests {
    use super::{canonical_digest, canonical_json, canonical_json_from_str};
    use serde_json::json;

    fn canonical(text: &str) -> Vec<u8> {
        canonical_json_from_str(text).expect("valid JSON text must parse")
    }

    #[test]
    fn object_keys_sort_by_unicode_code_point_order() {
        // 'A' (U+0041) < 'a' (U+0061) < 'b' (U+0062) < U+E000.
        let value = json!({ "b": 1, "a": 3, "A": 2, "\u{e000}": 4 });
        assert_eq!(
            canonical_json(&value),
            "{\"A\":2,\"a\":3,\"b\":1,\"\u{e000}\":4}".as_bytes()
        );
    }

    #[test]
    fn nested_objects_sort_keys_at_every_level() {
        let value = json!({ "z": { "b": 1, "a": 2 }, "y": 0 });
        assert_eq!(canonical_json(&value), b"{\"y\":0,\"z\":{\"a\":2,\"b\":1}}");
    }

    #[test]
    fn insignificant_whitespace_is_discarded() {
        assert_eq!(
            canonical("  { \"a\" : 1 ,\n\t\"b\" : [ 2 ,\n 3 ] }  "),
            b"{\"a\":1,\"b\":[2,3]}"
        );
    }

    #[test]
    fn equal_numbers_in_different_syntax_collapse() {
        for text in ["4", "4.0", "4e0", "4.0000", "40e-1"] {
            assert_eq!(
                canonical(text),
                b"4",
                "syntax variant {text} must canonicalize to 4"
            );
        }
    }

    #[test]
    fn floats_use_shortest_round_trip_without_exponent() {
        assert_eq!(canonical("0.1"), b"0.1");
        assert_eq!(canonical("1e21"), b"1000000000000000000000");
        assert_eq!(canonical("-0.0"), b"-0");
        assert_eq!(canonical("2.5e-8"), b"0.000000025");
    }

    #[test]
    fn integers_are_exact_digits() {
        assert_eq!(canonical("9223372036854775807"), b"9223372036854775807");
        assert_eq!(canonical("-9223372036854775808"), b"-9223372036854775808");
        assert_eq!(canonical("18446744073709551615"), b"18446744073709551615");
    }

    #[test]
    fn strings_use_minimal_escaping() {
        assert_eq!(canonical_json(&json!("a/b")), b"\"a/b\"");
        assert_eq!(
            canonical_json(&json!("quote:\" slash:/")),
            b"\"quote:\\\" slash:/\""
        );
        assert_eq!(canonical_json(&json!("日本語")), "\"日本語\"".as_bytes());
        assert_eq!(canonical_json(&json!("😀")), "\"😀\"".as_bytes());
    }

    #[test]
    fn control_characters_are_escaped() {
        assert_eq!(
            canonical_json(&json!("\t\n\r\u{8}\u{c}")),
            b"\"\\t\\n\\r\\b\\f\""
        );
        assert_eq!(
            canonical_json(&json!("a\u{0}b\u{1}\u{1f}c")),
            b"\"a\\u0000b\\u0001\\u001fc\""
        );
    }

    #[test]
    fn delete_is_printable_and_not_escaped() {
        let value = json!("\u{7f}");
        assert_eq!(canonical_json(&value), "\"\u{7f}\"".as_bytes());
    }

    #[test]
    fn arrays_preserve_order() {
        assert_eq!(canonical("[3,1,2]"), b"[3,1,2]");
        assert_eq!(canonical("[[[1]]]"), b"[[[1]]]");
    }

    #[test]
    fn literals_and_empty_containers() {
        assert_eq!(canonical("true"), b"true");
        assert_eq!(canonical("false"), b"false");
        assert_eq!(canonical("null"), b"null");
        assert_eq!(canonical("{}"), b"{}");
        assert_eq!(canonical("[]"), b"[]");
    }

    #[test]
    fn canonicalization_is_idempotent() {
        let first = canonical(r#"{"b":[1,{"d":2,"c":3}],"a":"x\ty"}"#);
        let reparsed = String::from_utf8(first.clone()).expect("canonical form is UTF-8 JSON");
        let second = canonical(&reparsed);
        assert_eq!(first, second);
    }

    #[test]
    fn duplicate_keys_use_parser_last_wins_semantics() {
        // docs/canonical-json.md §1 rule 8: typed digest inputs cannot have
        // duplicates; generic parsing documents the parser's behavior.
        assert_eq!(canonical(r#"{"a":1,"a":2}"#), b"{\"a\":2}");
    }

    #[test]
    fn non_finite_and_lone_surrogate_input_is_rejected() {
        assert!(canonical_json_from_str("NaN").is_err());
        assert!(canonical_json_from_str("\"\\ud800\"").is_err());
        assert!(canonical_json_from_str("{invalid}").is_err());
    }

    #[test]
    fn digest_of_empty_string_is_pinned() {
        // SHA-256 of the two-byte canonical encoding of "" — cross-checked
        // independently with Python hashlib.
        assert_eq!(
            canonical_digest(&json!("")),
            "12ae32cb1ec02d01eda3581b127c1fee3b0dc53572ed6baf239721a03d82e126"
        );
    }
}
