//! PRECHECK behaviour assertions (PR-058; RT-MOD-002, PM-01, design §8.2).
//! Everything is observable: which stable codes fire, the full-finding list,
//! and the acceptance-binding rule.

use okaki_precheck::{
    evaluate, primary_rejection_code, GateAcceptance, PrecheckRequest, SUPPORTED_FORMAT,
};

fn request() -> PrecheckRequest {
    PrecheckRequest {
        source_ref: "hf:owner/model@main".into(),
        expected_size_bytes: 12_000_000_000,
        free_capacity_bytes: 24_000_000_000,
        declared_format: "gguf".into(),
        declared_license: Some("mit".into()),
        gated: false,
    }
}

fn acceptance_for(source_ref: &str) -> GateAcceptance {
    GateAcceptance {
        acceptance_id: "acc-1".into(),
        source_ref: source_ref.into(),
        accepted_by: "operator".into(),
        accepted_at_unix_ms: 1_700_000_000_000,
    }
}

#[test]
fn a_fully_declared_request_passes_without_findings() {
    let report = evaluate(&request(), None);
    assert!(report.passed);
    assert!(report.findings.is_empty());
    assert!(report.rejected_codes().is_empty());
    assert!(primary_rejection_code(&report).is_none());
}

#[test]
fn expected_size_over_free_capacity_is_rejected() {
    let mut req = request();
    req.expected_size_bytes = 30_000_000_000;
    req.free_capacity_bytes = 24_000_000_000;
    let report = evaluate(&req, None);
    assert!(!report.passed);
    assert_eq!(
        report.rejected_codes(),
        vec!["OKK-MDL-CAPACITY-INSUFFICIENT"]
    );
}

#[test]
fn a_zero_declared_size_is_rejected_as_insufficient_metadata() {
    let mut req = request();
    req.expected_size_bytes = 0;
    let report = evaluate(&req, None);
    assert_eq!(
        report.rejected_codes(),
        vec!["OKK-MDL-CAPACITY-INSUFFICIENT"]
    );
}

#[test]
fn an_unsupported_declared_format_is_rejected() {
    let mut req = request();
    req.declared_format = "safetensors".into();
    let report = evaluate(&req, None);
    assert_eq!(report.rejected_codes(), vec!["OKK-MDL-FORMAT-UNSUPPORTED"]);
}

#[test]
fn the_format_gate_is_case_insensitive_for_gguf() {
    let mut req = request();
    req.declared_format = "GGUF".into();
    assert!(evaluate(&req, None).passed);
    req.declared_format = format!("{SUPPORTED_FORMAT} ");
    assert!(!evaluate(&req, None).passed);
}

#[test]
fn a_whitespace_only_license_is_rejected() {
    let mut req = request();
    req.declared_license = Some("   ".into());
    assert_eq!(
        evaluate(&req, None).rejected_codes(),
        vec!["OKK-MDL-LICENSE-UNDECLARED"]
    );
}

#[test]
fn a_missing_or_empty_license_is_rejected() {
    let mut req = request();
    req.declared_license = None;
    assert_eq!(
        evaluate(&req, None).rejected_codes(),
        vec!["OKK-MDL-LICENSE-UNDECLARED"]
    );
    req.declared_license = Some(String::new());
    assert_eq!(
        evaluate(&req, None).rejected_codes(),
        vec!["OKK-MDL-LICENSE-UNDECLARED"]
    );
}

#[test]
fn a_gated_model_without_acceptance_is_rejected() {
    let mut req = request();
    req.gated = true;
    let report = evaluate(&req, None);
    assert!(!report.passed);
    assert_eq!(
        report.rejected_codes(),
        vec!["OKK-MDL-GATE-ACCEPTANCE-REQUIRED"]
    );
    assert_eq!(
        primary_rejection_code(&report).as_deref(),
        Some("OKK-MDL-GATE-ACCEPTANCE-REQUIRED")
    );
}

#[test]
fn acceptance_for_the_same_source_ref_unlocks_a_gated_model() {
    let mut req = request();
    req.gated = true;
    let report = evaluate(&req, Some(&acceptance_for(&req.source_ref)));
    assert!(report.passed, "{:?}", report.findings);
}

#[test]
fn an_acceptance_for_another_model_does_not_unlock_it() {
    // The acceptance is bound to its source_ref: accepting model A must
    // never unlock model B, even with equal ids.
    let mut req = request();
    req.gated = true;
    let report = evaluate(&req, Some(&acceptance_for("hf:other/model@main")));
    assert_eq!(
        report.rejected_codes(),
        vec!["OKK-MDL-GATE-ACCEPTANCE-REQUIRED"]
    );
}

#[test]
fn all_failing_gates_report_at_once() {
    let mut req = request();
    req.expected_size_bytes = 0;
    req.declared_format = "safetensors".into();
    req.declared_license = None;
    req.gated = true;
    let report = evaluate(&req, None);
    assert_eq!(
        report.rejected_codes(),
        vec![
            "OKK-MDL-CAPACITY-INSUFFICIENT",
            "OKK-MDL-FORMAT-UNSUPPORTED",
            "OKK-MDL-LICENSE-UNDECLARED",
            "OKK-MDL-GATE-ACCEPTANCE-REQUIRED",
        ]
    );
    assert_eq!(
        primary_rejection_code(&report).as_deref(),
        Some("OKK-MDL-CAPACITY-INSUFFICIENT")
    );
}

#[test]
fn evaluate_is_deterministic_and_total() {
    let req = request();
    let a = evaluate(&req, None);
    let b = evaluate(&req, None);
    assert_eq!(a, b);
}

#[test]
fn acceptance_error_codes_map_to_the_registry() {
    use okaki_precheck::AcceptanceError;
    let not_found = AcceptanceError::NotFound {
        acceptance_id: "acc-9".into(),
    };
    assert_eq!(not_found.code().get(), "OKK-MDL-GATE-ACCEPTANCE-REQUIRED");
    let persist = AcceptanceError::Persist {
        reason: "disk".into(),
    };
    assert_eq!(persist.code().get(), "OKK-CPV-0001");
}
