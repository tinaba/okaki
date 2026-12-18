//! Observable-behaviour tests for credential intake (SEC-005, RT-MOD-010,
//! review PM-01): the three intake paths, config key-name rejection, and the
//! never-echo guarantees.

use okaki_credentials::{
    reject_credential_keys, resolve_from_env, resolve_interactive, CredentialError, Secret,
};

/// The negative test design-review EE asked for: "token pasted into config
/// file → rejected", with the refusal naming key paths and never the value.
#[test]
fn pasted_token_in_config_is_rejected_without_echoing_it() {
    let config = r#"
[service]
bind = "127.0.0.1:8443"

[acquisition]
hf_token = "hf_pasted_secret_value"
"#;
    let err = reject_credential_keys(config).unwrap_err();
    let message = err.to_string();
    assert!(message.contains("OKK-CRED-CONFIG-KEY"));
    assert!(message.contains("acquisition.hf_token"));
    assert!(
        !message.contains("hf_pasted_secret_value"),
        "refusal must never echo the credential value: {message}"
    );
}

#[test]
fn credential_pattern_keys_are_rejected_across_names_and_depths() {
    for key in ["hf_token", "api_key", "operator_password", "client_secret"] {
        let config = format!("[service]\nbind = \"127.0.0.1:8443\"\n\n{key} = \"x\"\n");
        assert!(
            reject_credential_keys(&config).is_err(),
            "expected rejection for key: {key}"
        );
    }
    let table_config = "[service]\nbind = \"127.0.0.1:8443\"\n\n[credentials]\nbearer = \"x\"\n";
    assert!(reject_credential_keys(table_config).is_err());
}

#[test]
fn non_credential_keys_and_numeric_counters_pass_the_scan() {
    let config = r#"
[service]
bind = "127.0.0.1:8443"

[engine]
binary_path = "C:/okaki/okaki-engine.exe"
restart_budget = 5

[limits]
max_tokens = 512
context_length = 8192
"#;
    reject_credential_keys(config).unwrap();
}

#[test]
fn env_intake_reads_provider_variable_and_missing_is_fail_closed() {
    // Distinctive value; env manipulation is single-threaded within this test.
    std::env::set_var("OKAKI_QATESTPROVIDER_TOKEN", "hf_env_intake_secret");
    let secret = resolve_from_env("qatestprovider").unwrap();
    assert_eq!(secret.reveal(), b"hf_env_intake_secret");
    std::env::remove_var("OKAKI_QATESTPROVIDER_TOKEN");

    let err = resolve_from_env("qatestprovider").unwrap_err();
    assert_eq!(err.code().get(), "OKK-CRED-MISSING");
}

#[test]
fn interactive_intake_accepts_supplied_answer_and_refuses_empty() {
    let secret =
        resolve_interactive("token: ", |_| Ok("hf_interactive_secret".to_owned())).unwrap();
    assert_eq!(secret.reveal(), b"hf_interactive_secret");

    let err = resolve_interactive("token: ", |_| Ok("   ".to_owned())).unwrap_err();
    assert_eq!(err.code().get(), "OKK-CRED-MISSING");

    let err = resolve_interactive("token: ", |_| Err(std::io::Error::other("no tty"))).unwrap_err();
    assert_eq!(err.code().get(), "OKK-CRED-MISSING");
}

#[test]
fn request_time_bearer_is_single_use_and_never_renders() {
    let mut bearer =
        okaki_credentials::RequestTimeBearer::new(Secret::new(b"hf_request_time_secret".to_vec()));
    assert!(!format!("{bearer:?}").contains("hf_request_time_secret"));

    let consumed = bearer.take().unwrap();
    assert_eq!(consumed.reveal(), b"hf_request_time_secret");
    assert!(bearer.is_consumed());

    let err = bearer.take().unwrap_err();
    assert_eq!(err.code().get(), "OKK-CRED-BEARER-REUSED");
}

#[test]
fn secret_debug_and_display_never_leak_the_value() {
    let secret = Secret::new(b"hf_never_echo_me".to_vec());
    assert!(!format!("{secret:?}").contains("hf_never_echo_me"));
    assert!(!format!("{secret}").contains("hf_never_echo_me"));
}

#[test]
fn error_variants_map_to_registry_codes() {
    let err = CredentialError::ConfigKey {
        paths: "service.hf_token".to_owned(),
    };
    assert_eq!(err.code().get(), "OKK-CRED-CONFIG-KEY");
    assert_eq!(CredentialError::Missing.code().get(), "OKK-CRED-MISSING");
    assert_eq!(
        CredentialError::BearerReused.code().get(),
        "OKK-CRED-BEARER-REUSED"
    );
}
