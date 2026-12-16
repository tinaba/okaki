//! Canonical JSON encoding and SHA-256 digests.
//!
//! Normative rules: `docs/canonical-json.md` §1. Digest rendering: SHA-256
//! over the canonical bytes, 64 lowercase hex characters, no prefix.

use crate::error::PlanDigestError;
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
/// and integer literals that cannot be preserved exactly (docs/canonical-json.md
/// §1 rule 6) are returned to the caller as [`PlanDigestError`];
/// canonicalization never substitutes a lossy value (fail-closed).
pub fn canonical_json_from_str(text: &str) -> Result<Vec<u8>, PlanDigestError> {
    check_integer_literals(text)?;
    let value: Value = serde_json::from_str(text)?;
    Ok(canonical_json(&value))
}

/// Reject integer literals the canonical number model cannot preserve
/// exactly (docs/canonical-json.md §1 rule 6).
///
/// `serde_json::Number` stores integers as `i64`/`u64` and everything else
/// as `f64`, so an integer literal outside those native ranges is silently
/// rounded at parse time: `18446744073709551617` and `18446744073709551616`
/// both become the same `f64` and would produce identical canonical bytes.
/// To keep distinct integers distinct, literals beyond the native range are
/// accepted only when they already are the fixed point of the canonical
/// rendering — the shortest round-trip digits of the nearest `f64`, which
/// is exactly what [`write_number`] emits for such values. Everything else
/// is rejected fail-closed.
///
/// The rule keeps the §1 re-parse guarantee intact: every canonical number
/// rendering is such a fixed point, so canonical bytes always re-parse.
/// Tokens that are not well-formed numbers are left to the JSON parser,
/// which reports them with its own error.
fn check_integer_literals(text: &str) -> Result<(), PlanDigestError> {
    let bytes = text.as_bytes();
    let mut in_string = false;
    let mut escaped = false;
    let mut index = 0;
    while index < bytes.len() {
        let byte = bytes[index];
        if in_string {
            // JSON strings: only `"` ends one, `\` escapes the next byte.
            if escaped {
                escaped = false;
            } else if byte == b'"' {
                in_string = false;
            } else if byte == b'\\' {
                escaped = true;
            }
            index += 1;
            continue;
        }
        if byte == b'"' {
            in_string = true;
            index += 1;
            continue;
        }
        // A number token starts with `-` or a digit outside strings; in
        // valid JSON nothing else can begin or continue one.
        if byte == b'-' || byte.is_ascii_digit() {
            let start = index;
            let mut end = index + 1;
            while end < bytes.len()
                && (bytes[end].is_ascii_digit()
                    || matches!(bytes[end], b'.' | b'e' | b'E' | b'+' | b'-'))
            {
                end += 1;
            }
            let token = &text[start..end];
            // Only integer-syntax tokens risk silent digit loss; exponent
            // and fractional forms are `f64` values by definition.
            if !token.contains(['.', 'e', 'E']) {
                check_integer_token(token)?;
            }
            index = end;
            continue;
        }
        index += 1;
    }
    Ok(())
}

fn check_integer_token(token: &str) -> Result<(), PlanDigestError> {
    // Native-range integers are exact by construction: positive literals
    // fit `u64`, negative literals fit `i64` (parsed signed, so i64::MIN's
    // digit string — one past i64::MAX in magnitude — still passes).
    match token.strip_prefix('-') {
        Some(_) if token.parse::<i64>().is_ok() => return Ok(()),
        None if token.parse::<u64>().is_ok() => return Ok(()),
        _ => {}
    }
    // Beyond the native range: keep only literals whose shortest round-trip
    // `f64` rendering reproduces the literal exactly, so two distinct
    // accepted literals can never canonicalize to the same bytes.
    let rounded: f64 = match token.parse() {
        Ok(value) => value,
        // Not a well-formed number: let the JSON parser report it.
        Err(_) => return Ok(()),
    };
    if rounded.to_string() == token {
        Ok(())
    } else {
        Err(PlanDigestError::IntegerLiteralNotExact {
            value: token.to_string(),
        })
    }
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
    use serde_json::{json, Value};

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
    fn equal_decimal_spellings_collapse_to_one_digest() {
        // PR #173 review regression: spellings of the same real number must
        // never diverge. With serde_json's `float_roundtrip`, all of these
        // parse to the nearest `f64` and render identically.
        let first = canonical("0.9999999999999999");
        assert_eq!(first, b"0.9999999999999999");
        for text in ["0.99999999999999990", "9.999999999999999e-1"] {
            assert_eq!(canonical(text), first, "spelling {text} must collapse");
        }
        // Re-parsing the canonical bytes is a fixed point.
        let reparsed = String::from_utf8(first.clone()).expect("canonical form is UTF-8 JSON");
        assert_eq!(canonical(&reparsed), first);
        // Digest-level equivalence for both spellings.
        let digest_of = |text: &str| {
            canonical_digest(&serde_json::from_str::<Value>(text).expect("valid JSON text"))
        };
        assert_eq!(
            digest_of("0.9999999999999999"),
            digest_of("0.99999999999999990")
        );
    }

    #[test]
    fn integer_literals_beyond_native_range_are_exact_or_rejected() {
        // PR #173 review regression: distinct integers beyond the native
        // range must never share canonical bytes. Lossy literals are
        // rejected fail-closed instead of being silently rounded to the
        // same `f64`.
        assert!(canonical_json_from_str("18446744073709551617").is_err()); // u64::MAX + 1
        assert!(canonical_json_from_str("18446744073709551618").is_err());
        assert!(canonical_json_from_str("-9223372036854775809").is_err()); // i64::MIN - 1
        assert!(canonical_json_from_str("-99999999999999999999").is_err());
        // 2^64 itself is not a fixed point (its canonical rendering ends in
        // ...552000), so the literal is rejected rather than re-rendered.
        assert!(canonical_json_from_str("18446744073709551616").is_err());
        // Fixed-point literals — the canonical renderings of large `f64`
        // values — keep their digits and re-parse to themselves.
        assert_eq!(
            canonical("1000000000000000000000"),
            b"1000000000000000000000"
        );
        assert_eq!(
            canonical("-1000000000000000000000"),
            b"-1000000000000000000000"
        );
        assert_eq!(canonical("18446744073709552000"), b"18446744073709552000");
        // Equal values collapse across syntaxes: `1e21` is the exponent form
        // of that fixed-point rendering.
        assert_eq!(canonical("1e21"), canonical("1000000000000000000000"));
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
