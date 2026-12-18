//! Model-acquisition PRECHECK evaluation (design §8 step 2; PR-058).
//!
//! Before any byte is downloaded, PRECHECK evaluates the acquisition request
//! against four gates and fails closed (RT-MOD-002):
//!
//! 1. **size vs capacity** — the declared expected size must fit the free
//!    capacity; otherwise `OKK-MDL-CAPACITY-INSUFFICIENT`.
//! 2. **format support** — only formats okaki can load and register are
//!    accepted (today: GGUF); otherwise `OKK-MDL-FORMAT-UNSUPPORTED`.
//! 3. **declared license metadata** — a model without declared license
//!    metadata is never acquired; otherwise `OKK-MDL-LICENSE-UNDECLARED`.
//! 4. **gated-model acceptance** — a gated repository requires an explicit
//!    operator acceptance recorded in the audit log before staging
//!    (PM-01); a missing acceptance yields
//!    `OKK-MDL-GATE-ACCEPTANCE-REQUIRED`.
//!
//! This crate owns the evaluation contract only: it is pure, deterministic,
//! and never touches the network, the filesystem, or the store. Persisting
//! gate acceptances, appending audit records, and exposing the CLI flow are
//! the control plane's job (okakid management surface). Credentials are not
//! an input here at all — PRECHECK evaluates *whether* auth is required;
//! credential intake is PR-061 (RT-MOD-002/010, SEC-005).

use okaki_errors::codes;
use serde::{Deserialize, Serialize};

/// The formats okaki can acquire and register today. PRECHECK is a declared
/// metadata gate; the structural GGUF lint runs later in VERIFY (SEC-006).
pub const SUPPORTED_FORMAT: &str = "gguf";

/// What PRECHECK needs to know about a candidate acquisition. Every field is
/// declared metadata from RESOLVE — nothing here is measured at PRECHECK
/// time, which keeps the gate deterministic and offline.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct PrecheckRequest {
    /// The pinned source reference the acquisition will use (design §5.4).
    pub source_ref: String,
    /// Publisher-declared download size in bytes.
    pub expected_size_bytes: u64,
    /// Free capacity on the model store volume, in bytes, at request time.
    pub free_capacity_bytes: u64,
    /// Publisher-declared container format, compared case-insensitively.
    pub declared_format: String,
    /// Publisher-declared license identifier (e.g. an SPDX id); `None` or
    /// empty means undeclared.
    pub declared_license: Option<String>,
    /// Whether the source repository is access-gated (accepted terms).
    pub gated: bool,
}

/// A stable registry code (`schema/errors.yaml`) plus operator-facing
/// detail. Codes come from `okaki_errors::codes`; nothing invents literals.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PrecheckFinding {
    pub code: String,
    pub detail: String,
}

impl PrecheckFinding {
    fn new(code: &'static str, detail: impl Into<String>) -> Self {
        Self {
            code: code.to_string(),
            detail: detail.into(),
        }
    }
}

/// Outcome of [`evaluate`]: every finding, so the operator sees all gates
/// that failed at once instead of one per retry.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct PrecheckReport {
    /// `true` only when `findings` is empty.
    pub passed: bool,
    pub findings: Vec<PrecheckFinding>,
}

impl PrecheckReport {
    /// The stable codes this report rejected on, in finding order. The
    /// control plane audits and surfaces exactly these.
    pub fn rejected_codes(&self) -> Vec<&str> {
        self.findings.iter().map(|f| f.code.as_str()).collect()
    }
}

/// An operator's explicit acceptance of a gated model's terms. The control
/// plane mints this only through the audited acknowledgment path (console
/// modal / CLI, PM-01) and records it in the audit log; PRECHECK consumes
/// it as evidence, never mints it.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct GateAcceptance {
    /// Opaque id the control plane assigned when the acceptance was audited.
    pub acceptance_id: String,
    /// The source reference the operator accepted terms for. PRECHECK
    /// requires this to equal the request's `source_ref`, so an acceptance
    /// for one model can never unlock another.
    pub source_ref: String,
    /// Who accepted (local operator identity string).
    pub accepted_by: String,
    /// When (unix ms) the operator accepted.
    pub accepted_at_unix_ms: u64,
}

/// Evaluates a PRECHECK request against the four §8.2 gates. Deterministic
/// and pure: the same inputs and the same acceptance evidence always give
/// the same report.
pub fn evaluate(request: &PrecheckRequest, acceptance: Option<&GateAcceptance>) -> PrecheckReport {
    let mut findings = Vec::new();

    // Gate 1 — expected size vs free capacity (RT-MOD-002).
    if request.expected_size_bytes == 0 {
        findings.push(PrecheckFinding::new(
            codes::OKK_MDL_CAPACITY_INSUFFICIENT,
            "expected size is zero: the publisher declared no downloadable size".to_string(),
        ));
    } else if request.expected_size_bytes > request.free_capacity_bytes {
        findings.push(PrecheckFinding::new(
            codes::OKK_MDL_CAPACITY_INSUFFICIENT,
            format!(
                "expected size {} bytes exceeds free capacity {} bytes",
                request.expected_size_bytes, request.free_capacity_bytes
            ),
        ));
    }

    // Gate 2 — format support.
    if !request
        .declared_format
        .eq_ignore_ascii_case(SUPPORTED_FORMAT)
    {
        findings.push(PrecheckFinding::new(
            codes::OKK_MDL_FORMAT_UNSUPPORTED,
            format!(
                "declared format `{}` is not supported for acquisition (supported: {SUPPORTED_FORMAT})",
                request.declared_format
            ),
        ));
    }

    // Gate 3 — declared license metadata. Whitespace-only declarations are
    // treated like an absent license: they carry no license identity.
    match request.declared_license.as_deref().map(str::trim) {
        None | Some("") => findings.push(PrecheckFinding::new(
            codes::OKK_MDL_LICENSE_UNDECLARED,
            "the model declares no license metadata; okaki does not acquire models of unknown license".to_string(),
        )),
        _ => {}
    }

    // Gate 4 — gated-model operator acceptance (PM-01).
    if request.gated {
        match acceptance {
            None => findings.push(PrecheckFinding::new(
                codes::OKK_MDL_GATE_ACCEPTANCE_REQUIRED,
                "the source repository is gated and no operator acceptance was provided; \
                 accept the model terms through the audited acknowledgment flow first"
                    .to_string(),
            )),
            Some(a) if a.source_ref != request.source_ref => findings.push(PrecheckFinding::new(
                codes::OKK_MDL_GATE_ACCEPTANCE_REQUIRED,
                format!(
                    "the provided acceptance `{}` is for `{}`, not for `{}`",
                    a.acceptance_id, a.source_ref, request.source_ref
                ),
            )),
            Some(_) => {}
        }
    }

    PrecheckReport {
        passed: findings.is_empty(),
        findings,
    }
}

/// Maps a report's findings to a single stable rejection code for transport
/// surfaces that carry one code: the first finding wins, with the full list
/// preserved in the payload.
pub fn primary_rejection_code(report: &PrecheckReport) -> Option<String> {
    report.findings.first().map(|f| f.code.clone())
}

/// Errors the control-plane persistence layer reports when an acceptance
/// cannot be honored; the code is a registry constant, the detail is for
/// logs and audit.
#[derive(Clone, Debug, thiserror::Error)]
pub enum AcceptanceError {
    /// The referenced acceptance id does not exist in the store.
    #[error("gate acceptance `{acceptance_id}` was not found")]
    NotFound { acceptance_id: String },
    /// The audit append or store write failed; acceptance is fail-closed
    /// with the write. Surfaces as the control plane's generic internal
    /// error (`OKK-CPV-0001`), not a model-registry code: no acceptance
    /// record exists, so PRECHECK keeps failing closed on its own.
    #[error("failed to persist gate acceptance: {reason}")]
    Persist { reason: String },
}

impl AcceptanceError {
    pub fn code(&self) -> okaki_errors::ErrorCode {
        match self {
            Self::NotFound { .. } => {
                okaki_errors::ErrorCode(codes::OKK_MDL_GATE_ACCEPTANCE_REQUIRED)
            }
            Self::Persist { .. } => okaki_errors::ErrorCode(codes::OKK_CPV_0001),
        }
    }
}
