//! Conformance-client harness (PR-051): profile-agnostic case runner
//! reused by PR-052..056.
//!
//! A case is a request fixture plus an expectation. `run_case` applies
//! the profile's validator (the same function the adapter serves) and
//! reports whether the observed outcome matches the expectation, so a
//! profile doc's tables are executable rather than prose only.

use serde::{Deserialize, Serialize};
use serde_json::Value;

/// Expected outcome of a conformance case.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum Expectation {
    /// Request must be accepted by field validation.
    Accepted,
    /// Request must be rejected; each listed field must be named.
    RejectedFields(Vec<String>),
}

/// One conformance case against one profile.
#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct ConformanceCase {
    pub name: String,
    pub request: Value,
    pub expect: Expectation,
}

/// Outcome of running one case.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CaseResult {
    pub name: String,
    pub passed: bool,
    pub detail: String,
}

/// Run `case` against `validate` (a profile's request validator) and
/// report pass/fail with a human-readable detail line.
pub fn run_case(
    case: &ConformanceCase,
    validate: impl Fn(&Value) -> Vec<super::FieldRejection>,
) -> CaseResult {
    let rejected: Vec<String> = validate(&case.request)
        .into_iter()
        .map(|r| r.field)
        .collect();
    let (passed, detail) = match &case.expect {
        Expectation::Accepted if rejected.is_empty() => (true, "accepted".to_owned()),
        Expectation::Accepted => (false, format!("expected accepted, rejected: {rejected:?}")),
        Expectation::RejectedFields(want) => {
            let mut got = rejected.clone();
            let mut want_sorted = want.clone();
            got.sort();
            want_sorted.sort();
            if got == want_sorted {
                (true, format!("rejected fields: {got:?}"))
            } else {
                (
                    false,
                    format!("expected rejected {want_sorted:?}, got {got:?}"),
                )
            }
        }
    };
    CaseResult {
        name: case.name.clone(),
        passed,
        detail,
    }
}

/// Run all `cases` against `validate`; returns results in input order.
pub fn run_suite(
    cases: &[ConformanceCase],
    validate: impl Fn(&Value) -> Vec<super::FieldRejection>,
) -> Vec<CaseResult> {
    cases.iter().map(|case| run_case(case, &validate)).collect()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::chat;
    use serde_json::json;

    fn cases() -> Vec<ConformanceCase> {
        vec![
            ConformanceCase {
                name: "minimal chat request".to_owned(),
                request: json!({"model": "m", "messages": [{"role": "user", "content": "hi"}]}),
                expect: Expectation::Accepted,
            },
            ConformanceCase {
                name: "penalty fields rejected".to_owned(),
                request: json!({"model": "m", "messages": [], "frequency_penalty": 1.0, "presence_penalty": 1.0}),
                expect: Expectation::RejectedFields(vec![
                    "frequency_penalty".to_owned(),
                    "presence_penalty".to_owned(),
                ]),
            },
        ]
    }

    #[test]
    fn chat_suite_passes() {
        let results = run_suite(&cases(), chat::validate_request);
        assert!(results.iter().all(|r| r.passed), "{results:?}");
    }

    #[test]
    fn mismatched_expectation_reports_failure() {
        let case = ConformanceCase {
            name: "wrong expectation".to_owned(),
            request: json!({"model": "m", "messages": [], "logprobs": true}),
            expect: Expectation::Accepted,
        };
        let result = run_case(&case, chat::validate_request);
        assert!(!result.passed);
        assert!(result.detail.contains("logprobs"));
    }
}
