//! Credential intake for gated-model acquisition (design §8 step 2 PRECHECK,
//! review PM-01; SEC-005, RT-MOD-010).
//!
//! Tokens enter the system through exactly three intake paths:
//!
//! 1. an environment variable (`OKAKI_<PROVIDER>_TOKEN`, e.g. `OKAKI_HF_TOKEN`),
//! 2. an interactive operator prompt (CLI), or
//! 3. a **request-time-only** bearer supplied to the management API for one
//!    acquisition, which is never stored.
//!
//! Credentials are never written to config, logs, manifests, or bundles and
//! are never echoed in command output: [`Secret`] redacts itself in `Debug`
//! and `Display` and zeroes its buffer on drop, and a config file carrying a
//! credential-pattern key name is rejected at parse time
//! (`OKK-CRED-CONFIG-KEY`).

use errors::{codes, ErrorCode};
use std::fmt;

/// A secret value that never renders itself and is zeroed when dropped.
///
/// `Debug`/`Display` print a fixed redaction marker with the byte length so
/// log lines and error messages can mention the secret's presence without
/// echoing it (SEC-005). Callers must pass the value to a consumer
/// directly and must not copy it into any serialized structure.
pub struct Secret(Vec<u8>);

impl Secret {
    /// Wrap a plaintext secret. The caller should avoid keeping another copy.
    pub fn new(value: impl Into<Vec<u8>>) -> Self {
        Self(value.into())
    }

    /// Explicit access for the single consumer that needs the plaintext
    /// (for example the HTTP client building one `Authorization` header).
    /// Nothing else in this crate can reach the bytes.
    pub fn reveal(&self) -> &[u8] {
        &self.0
    }

    /// Length in bytes, safe to log (never the value itself).
    pub fn len(&self) -> usize {
        self.0.len()
    }

    pub fn is_empty(&self) -> bool {
        self.0.is_empty()
    }
}

impl fmt::Debug for Secret {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "Secret(<redacted>, {} bytes)", self.0.len())
    }
}

impl fmt::Display for Secret {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str("<redacted>")
    }
}

impl Drop for Secret {
    fn drop(&mut self) {
        // Best-effort zeroization of the heap buffer. Rust gives no way to
        // pin against copies made before the drop, which is why the intake
        // paths here never clone and never serialize (OD-4: DPAPI storage is
        // deferred; env/interactive/request-time-only are the only paths).
        for byte in self.0.iter_mut() {
            *byte = 0;
        }
    }
}

/// Key-name segments that mark a config key as a credential carrier.
///
/// A TOML key is split on non-alphanumeric characters (`_`, `-`, `.`) and
/// matched case-insensitively; a key matches when any segment is listed here.
/// Bare `key`/`keys` are included fail-closed: in okaki configuration a
/// string-valued `*key*` is a credential until proven otherwise, and an
/// innocent use of such a name is a rename away.
const CREDENTIAL_KEY_SEGMENTS: &[&str] = &[
    "token",
    "tokens",
    "secret",
    "secrets",
    "password",
    "passwd",
    "apikey",
    "key",
    "keys",
    "credential",
    "credentials",
    "bearer",
    "privatekey",
    "accesskey",
];

/// A key (dotted path) that must not carry a credential value in config.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CredentialKeyHit {
    /// Dotted key path with array indexes, e.g. `acquisition.hf_token` or
    /// `providers[0].hf_token`. Key names only — never values (SEC-005: the
    /// scan must not leak what it found).
    pub path: String,
}

/// Fail-closed credential-intake errors, each with its registry code.
#[derive(Clone, Debug, PartialEq, Eq, thiserror::Error)]
pub enum CredentialError {
    /// `OKK-CRED-CONFIG-KEY`: the config file carries credential-pattern key
    /// name(s) with string values; the config is refused whole.
    #[error("OKK-CRED-CONFIG-KEY: config file must not carry credential values (found key path(s): {paths}); supply credentials via the OKAKI_<PROVIDER>_TOKEN environment variable, an interactive prompt, or a request-time-only management-API bearer instead (SEC-005, design §8 PRECHECK)")]
    ConfigKey { paths: String },
    /// `OKK-CRED-MISSING`: a gated model was requested but no credential was
    /// supplied through an allowed intake path.
    #[error("OKK-CRED-MISSING: gated model requires operator credentials, but none were supplied via environment variable or interactive prompt; acquisition was refused fail-closed (RT-MOD-010)")]
    Missing,
    /// `OKK-CRED-BEARER-REUSED`: a request-time-only bearer was presented for
    /// a second acquisition; bearers are single-use and never stored.
    #[error("OKK-CRED-BEARER-REUSED: the request-time-only bearer was already consumed by one acquisition and is never stored; present a fresh bearer for a new acquisition (design §8 PRECHECK, review PM-01)")]
    BearerReused,
}

impl CredentialError {
    pub fn code(&self) -> ErrorCode {
        match self {
            Self::ConfigKey { .. } => ErrorCode(codes::OKK_CRED_CONFIG_KEY),
            Self::Missing => ErrorCode(codes::OKK_CRED_MISSING),
            Self::BearerReused => ErrorCode(codes::OKK_CRED_BEARER_REUSED),
        }
    }
}

fn key_matches_credential_pattern(key: &str) -> bool {
    key.split(|c: char| !c.is_alphanumeric())
        .filter(|segment| !segment.is_empty())
        .any(|segment| {
            let lowered = segment.to_ascii_lowercase();
            CREDENTIAL_KEY_SEGMENTS.contains(&lowered.as_str())
        })
}

/// True when a TOML value plausibly carries a credential: a string, or an
/// array holding at least one string. Numeric/boolean values under a
/// pattern-named key (e.g. a hypothetical `max_tokens = 512`) are not
/// credential carriers and stay allowed.
fn value_carries_secret(value: &toml::Value) -> bool {
    match value {
        toml::Value::String(_) => true,
        toml::Value::Array(items) => items.iter().any(value_carries_secret),
        _ => false,
    }
}

fn walk(table: &toml::value::Table, prefix: &str, hits: &mut Vec<CredentialKeyHit>) {
    for (key, value) in table {
        let path = if prefix.is_empty() {
            key.clone()
        } else {
            format!("{prefix}.{key}")
        };
        match value {
            toml::Value::Table(nested) => walk(nested, &path, hits),
            toml::Value::Array(items) => {
                // The array's own key is checked as a string-array carrier
                // (e.g. `hf_tokens = ["..."]`); elements are then walked so
                // table arrays and inline-table arrays are not skipped.
                walk_array(items, &path, hits);
                if key_matches_credential_pattern(key) && value_carries_secret(value) {
                    hits.push(CredentialKeyHit { path });
                }
            }
            _ => {
                if key_matches_credential_pattern(key) && value_carries_secret(value) {
                    hits.push(CredentialKeyHit { path });
                }
            }
        }
    }
}

/// Descends into array elements — TOML tables (`[[providers]]`), inline
/// tables in arrays, and nested arrays — reporting element indexes in key
/// paths (`providers[0].hf_token`) so a pasted token inside a table array
/// is identified instead of slipping past the scan. Bare scalars carry no
/// key of their own; the owning key is checked by `walk`.
fn walk_array(items: &[toml::Value], prefix: &str, hits: &mut Vec<CredentialKeyHit>) {
    for (index, item) in items.iter().enumerate() {
        let path = format!("{prefix}[{index}]");
        match item {
            toml::Value::Table(nested) => walk(nested, &path, hits),
            toml::Value::Array(nested) => walk_array(nested, &path, hits),
            _ => {}
        }
    }
}

/// Find credential-pattern key paths in raw config text.
///
/// A document this scanner cannot parse yields no hits: the ordinary strict
/// config parse rejects malformed TOML fail-closed with its own code right
/// after this scan, so no unreadable document slips through.
pub fn find_credential_keys(text: &str) -> Result<Vec<CredentialKeyHit>, CredentialError> {
    let document: toml::Value = match text.parse() {
        Ok(value) => value,
        Err(_) => return Ok(Vec::new()),
    };
    let mut hits = Vec::new();
    if let toml::Value::Table(root) = &document {
        walk(root, "", &mut hits);
    }
    Ok(hits)
}

/// Refuse config text that carries credential-pattern key names (design §8
/// step 2: "config parsing rejects key names matching a credential pattern").
/// Called by `okaki-config` before deserialization so a pasted token is
/// rejected with `OKK-CRED-CONFIG-KEY` instead of a generic parse error.
pub fn reject_credential_keys(text: &str) -> Result<(), CredentialError> {
    let hits = find_credential_keys(text)?;
    if hits.is_empty() {
        return Ok(());
    }
    Err(CredentialError::ConfigKey {
        paths: hits
            .iter()
            .map(|hit| hit.path.as_str())
            .collect::<Vec<_>>()
            .join(", "),
    })
}

/// The environment variable name for a provider's token, e.g. `HF` →
/// `OKAKI_HF_TOKEN` (design-review PM-01 TF position).
pub fn env_var_name(provider: &str) -> String {
    format!("OKAKI_{}_TOKEN", provider.to_ascii_uppercase())
}

/// Resolve a provider credential from the environment (intake path 1).
/// Missing or empty variables are [`CredentialError::Missing`], never an
/// empty-string token.
pub fn resolve_from_env(provider: &str) -> Result<Secret, CredentialError> {
    match std::env::var(env_var_name(provider)) {
        Ok(value) if !value.trim().is_empty() => Ok(Secret::new(value.into_bytes())),
        _ => Err(CredentialError::Missing),
    }
}

/// Resolve a credential through an interactive operator prompt (intake
/// path 2). The reader is injected so the CLI can bind it to a terminal
/// echo-suppressing prompt; this function never echoes anything itself and
/// reports an empty answer as [`CredentialError::Missing`].
pub fn resolve_interactive(
    prompt: &str,
    mut read_line: impl FnMut(&str) -> Result<String, std::io::Error>,
) -> Result<Secret, CredentialError> {
    let answer = read_line(prompt).map_err(|_| CredentialError::Missing)?;
    if answer.trim().is_empty() {
        return Err(CredentialError::Missing);
    }
    Ok(Secret::new(answer.into_bytes()))
}

/// A request-time-only bearer (intake path 3, review PM-01): the management
/// API may accept one bearer for **one acquisition** and must never store
/// it. `take` consumes the secret; a second `take` fails with
/// `OKK-CRED-BEARER-REUSED`. The type deliberately has no `Clone`, no
/// `Serialize`, and a redacting `Debug`, so storing or echoing it is not
/// expressible through this crate.
#[derive(Default)]
pub struct RequestTimeBearer {
    token: Option<Secret>,
}

impl RequestTimeBearer {
    pub fn new(token: Secret) -> Self {
        Self { token: Some(token) }
    }

    /// Consume the bearer for the single acquisition it was presented for.
    pub fn take(&mut self) -> Result<Secret, CredentialError> {
        self.token.take().ok_or(CredentialError::BearerReused)
    }

    pub fn is_consumed(&self) -> bool {
        self.token.is_none()
    }
}

impl fmt::Debug for RequestTimeBearer {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match &self.token {
            Some(_) => f.write_str("RequestTimeBearer(<redacted, pending>)"),
            None => f.write_str("RequestTimeBearer(<consumed>)"),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn secret_never_renders_its_value() {
        let secret = Secret::new(b"hf_super_secret_token".to_vec());
        let debug = format!("{secret:?}");
        let display = format!("{secret}");
        assert!(!debug.contains("hf_super_secret_token"));
        assert!(!display.contains("hf_super_secret_token"));
        assert!(debug.contains("redacted"));
        assert_eq!(secret.reveal(), b"hf_super_secret_token");
    }

    #[test]
    fn credential_key_segments_match_snake_case_names() {
        assert!(key_matches_credential_pattern("hf_token"));
        assert!(key_matches_credential_pattern("api_key"));
        assert!(key_matches_credential_pattern("APIKey"));
        assert!(key_matches_credential_pattern("operator-password"));
        assert!(!key_matches_credential_pattern("tokenizer"));
        assert!(!key_matches_credential_pattern("monkey"));
        assert!(!key_matches_credential_pattern("bind"));
    }

    #[test]
    fn scan_flags_string_valued_credential_keys_only() {
        let hits = find_credential_keys(
            r#"
[service]
bind = "127.0.0.1:8443"

[acquisition]
hf_token = "hf_pasted_secret"
max_tokens = 512
"#,
        )
        .unwrap();
        assert_eq!(hits.len(), 1);
        assert_eq!(hits[0].path, "acquisition.hf_token");
    }

    #[test]
    fn scan_flags_credential_keys_inside_table_arrays() {
        let hits = find_credential_keys(
            r#"
[[providers]]
name = "org/model-a"

[[providers]]
name = "org/model-b"
hf_token = "hf_pasted_in_array"
max_tokens = 512
"#,
        )
        .unwrap();
        assert_eq!(hits.len(), 1);
        assert_eq!(hits[0].path, "providers[1].hf_token");
    }

    #[test]
    fn scan_flags_nested_inline_table_arrays_without_losing_string_arrays() {
        let hits = find_credential_keys(
            r#"
hf_tokens = ["hf_plain_string_array"]
[[inline_list]]
api_key = "hf_inline_table_secret"
"#,
        )
        .unwrap();
        let paths: Vec<&str> = hits.iter().map(|hit| hit.path.as_str()).collect();
        assert!(paths.contains(&"hf_tokens"));
        assert!(paths.contains(&"inline_list[0].api_key"));
    }

    #[test]
    fn scan_error_lists_key_paths_never_values() {
        let err =
            reject_credential_keys("[acquisition]\nhf_token = \"hf_pasted_secret\"\n").unwrap_err();
        let message = err.to_string();
        assert!(message.contains("OKK-CRED-CONFIG-KEY"));
        assert!(message.contains("acquisition.hf_token"));
        assert!(!message.contains("hf_pasted_secret"));
    }
}
