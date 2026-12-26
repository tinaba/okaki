//! Runtime profile quality engine (PR-075..077, RT-QI-001..009, design §6.1).
//!
//! `EXACT` rejects any candidate that does not preserve every identity
//! invariant; `PERFORMANCE` / `CAPACITY` preserve identity but may change
//! placement only; `BEST_EFFORT` defers to the versioned allowlist and
//! requires authorization before execution. No silent semantic change
//! (RT-QI-001) is possible through any path.

#![allow(non_camel_case_types)]

use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum RuntimeProfile {
    EXACT,
    PERFORMANCE,
    CAPACITY,
    BEST_EFFORT,
    MANUAL,
}

impl RuntimeProfile {
    pub fn as_str(&self) -> &'static str {
        match self {
            RuntimeProfile::EXACT => "EXACT",
            RuntimeProfile::PERFORMANCE => "PERFORMANCE",
            RuntimeProfile::CAPACITY => "CAPACITY",
            RuntimeProfile::BEST_EFFORT => "BEST_EFFORT",
            RuntimeProfile::MANUAL => "MANUAL",
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct RequestIdentity {
    pub model_id: String,
    pub graph_semantics: String,
    pub tokenizer: String,
    pub chat_template: String,
    pub requested_context_tokens: i64,
    pub kv_cache_precision: String,
    pub quantization: String,
    pub numeric_policy: String,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum Placement {
    GpuOnly,
    RamBacked,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Candidate {
    pub model_id: String,
    pub graph_semantics: String,
    pub tokenizer: String,
    pub chat_template: String,
    pub context_limit_tokens: i64,
    pub kv_cache_precision: String,
    pub quantization: String,
    pub numeric_policy: String,
    pub placement: Placement,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub enum Decision {
    Accept,
    Reject(String),
    AllowlistRequired,
}

impl Decision {
    pub fn is_accept(&self) -> bool {
        matches!(self, Decision::Accept)
    }
}

/// Check a candidate against the requested identity under `profile`.
/// `EXACT`: any identity/context deviation is rejected (RT-QI-002).
/// `PERFORMANCE`/`CAPACITY`: identity must be preserved (RT-QI-003);
/// placement is free. `BEST_EFFORT`: deferred to the allowlist (PR-076).
/// `MANUAL`: explicit administrator values, no implicit check.
pub fn evaluate(
    profile: RuntimeProfile,
    identity: &RequestIdentity,
    candidate: &Candidate,
) -> Decision {
    match profile {
        RuntimeProfile::MANUAL => Decision::Accept,
        RuntimeProfile::BEST_EFFORT => Decision::AllowlistRequired,
        RuntimeProfile::EXACT | RuntimeProfile::PERFORMANCE | RuntimeProfile::CAPACITY => {
            if candidate.model_id != identity.model_id {
                return Decision::Reject("model identity changed".into());
            }
            if candidate.graph_semantics != identity.graph_semantics {
                return Decision::Reject("graph semantics changed".into());
            }
            if candidate.tokenizer != identity.tokenizer {
                return Decision::Reject("tokenizer changed".into());
            }
            if candidate.chat_template != identity.chat_template {
                return Decision::Reject("chat template changed".into());
            }
            if candidate.context_limit_tokens < identity.requested_context_tokens {
                return Decision::Reject("context limit reduced below requested".into());
            }
            if candidate.kv_cache_precision != identity.kv_cache_precision {
                return Decision::Reject("KV-cache precision lowered".into());
            }
            if candidate.quantization != identity.quantization {
                return Decision::Reject("quantization changed".into());
            }
            if candidate.numeric_policy != identity.numeric_policy {
                return Decision::Reject("numeric policy changed".into());
            }
            Decision::Accept
        }
    }
}

// ---------------------------------------------------------------------------
// PR-076: BEST_EFFORT allowlist data model (RT-QI-004, RT-QI-005, RT-QI-009)
// ---------------------------------------------------------------------------

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
pub enum AllowlistField {
    ContextLength,
    KvCachePrecision,
    Quantization,
    ModelIdentity,
    GraphSemantics,
    Tokenizer,
    ChatTemplate,
    ExpertCount,
    ExpertTopK,
    RouterSemantics,
    DraftModelUse,
    Placement,
}

impl AllowlistField {
    pub fn as_str(&self) -> &'static str {
        match self {
            AllowlistField::ContextLength => "context_length",
            AllowlistField::KvCachePrecision => "kv_cache_precision",
            AllowlistField::Quantization => "quantization",
            AllowlistField::ModelIdentity => "model_identity",
            AllowlistField::GraphSemantics => "graph_semantics",
            AllowlistField::Tokenizer => "tokenizer",
            AllowlistField::ChatTemplate => "chat_template",
            AllowlistField::ExpertCount => "expert_count",
            AllowlistField::ExpertTopK => "expert_top_k",
            AllowlistField::RouterSemantics => "router_semantics",
            AllowlistField::DraftModelUse => "draft_model_use",
            AllowlistField::Placement => "placement",
        }
    }
}

/// Fields that shall never be allowlist entries (RT-QI-005). Their absence
/// from the allowlist is structural: [`Allowlist::is_allowed`] returns
/// `false` for them regardless of the entries present.
pub const PROHIBITED_FIELDS: [AllowlistField; 7] = [
    AllowlistField::ModelIdentity,
    AllowlistField::GraphSemantics,
    AllowlistField::Tokenizer,
    AllowlistField::ChatTemplate,
    AllowlistField::ExpertCount,
    AllowlistField::ExpertTopK,
    AllowlistField::RouterSemantics,
];

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct AllowlistEntry {
    pub field: AllowlistField,
    /// Numeric bounds (inclusive) when the field is numeric.
    pub min: Option<i64>,
    pub max: Option<i64>,
    /// Exact permitted values for non-numeric fields (e.g. `"f16"`, `"q4_K_M"`).
    pub permitted_values: Vec<String>,
    pub approver: String,
    pub rationale: String,
    /// RFC3339 expiration; `None` = no expiration.
    pub expiration: Option<String>,
    pub api_behavior: String,
}

impl AllowlistEntry {
    /// Validate metadata required by RT-QI-004.
    pub fn validate(&self) -> Result<(), String> {
        if self.approver.trim().is_empty() {
            return Err(format!("{}: approver is empty", self.field.as_str()));
        }
        if self.rationale.trim().is_empty() {
            return Err(format!("{}: rationale is empty", self.field.as_str()));
        }
        if self.api_behavior.trim().is_empty() {
            return Err(format!("{}: api_behavior is empty", self.field.as_str()));
        }
        if let (Some(min), Some(max)) = (self.min, self.max) {
            if min > max {
                return Err(format!("{}: min {min} > max {max}", self.field.as_str()));
            }
        }
        Ok(())
    }

    fn contains(&self, value: &str) -> bool {
        if let Ok(n) = value.parse::<i64>() {
            if let Some(min) = self.min {
                if n < min {
                    return false;
                }
            }
            if let Some(max) = self.max {
                if n > max {
                    return false;
                }
            }
            return self.min.is_some()
                || self.max.is_some()
                || self.permitted_values.iter().any(|v| v == value);
        }
        self.permitted_values.iter().any(|v| v == value)
    }

    fn is_expired(&self, now_rfc3339: &str) -> bool {
        // RFC3339 strings compare lexicographically in chronological order.
        match &self.expiration {
            Some(exp) => now_rfc3339 >= exp.as_str(),
            None => false,
        }
    }
}

#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct Allowlist {
    pub revision: u64,
    pub entries: Vec<AllowlistEntry>,
}

impl Allowlist {
    pub fn new(revision: u64, entries: Vec<AllowlistEntry>) -> Self {
        Self { revision, entries }
    }

    pub fn validate(&self) -> Result<(), String> {
        for e in &self.entries {
            e.validate()?;
        }
        Ok(())
    }

    /// `false` for every prohibited field, structurally (RT-QI-005);
    /// otherwise true when an unexpired entry covers `value` (RT-QI-009).
    pub fn is_allowed(&self, field: AllowlistField, value: &str, now_rfc3339: &str) -> bool {
        if PROHIBITED_FIELDS.contains(&field) {
            return false;
        }
        self.entries
            .iter()
            .find(|e| e.field == field)
            .is_some_and(|e| !e.is_expired(now_rfc3339) && e.contains(value))
    }

    /// The entry for `field`, if any (used to prove prohibited fields absent).
    pub fn entry(&self, field: AllowlistField) -> Option<&AllowlistEntry> {
        self.entries.iter().find(|e| e.field == field)
    }
}

// ---------------------------------------------------------------------------
// PR-077: Authorization + disclosure (RT-QI-006..008, AC-007)
// ---------------------------------------------------------------------------

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ProposedChange {
    pub field: AllowlistField,
    pub before: String,
    pub after: String,
    pub reason: String,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum Authorization {
    RequestLevel,
    PolicyLevel,
    None,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct FallbackDecision {
    pub field: AllowlistField,
    pub from_value: String,
    pub to_value: String,
    pub reason: String,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct Disclosure {
    pub effective_runtime_profile: String,
    pub fallback_decisions: Vec<FallbackDecision>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct AuditRecord {
    pub request_id: String,
    pub policy_revision: u64,
    pub field: AllowlistField,
    pub before: String,
    pub after: String,
    pub reason: String,
    pub actor: String,
}

#[derive(Debug, PartialEq, Eq)]
pub enum BestEffortError {
    NotAllowlisted(AllowlistField),
    Unauthorized,
}

impl BestEffortError {
    pub fn as_str(&self) -> &'static str {
        match self {
            BestEffortError::NotAllowlisted(_) => "not_in_allowlist",
            BestEffortError::Unauthorized => "unauthorized",
        }
    }
}

/// Propose-then-authorize flow (RT-QI-006): every proposed change must be
/// in the allowlist (RT-QI-009 fail-closed) and authorized at request or
/// policy level. On success returns the disclosure metadata (RT-QI-007) and
/// one audit record per change (RT-QI-008).
pub fn apply_best_effort(
    proposed: &[ProposedChange],
    auth: Authorization,
    allowlist: &Allowlist,
    now_rfc3339: &str,
    request_id: &str,
    policy_revision: u64,
    actor: &str,
) -> Result<(Disclosure, Vec<AuditRecord>), BestEffortError> {
    for change in proposed {
        if !allowlist.is_allowed(change.field, &change.after, now_rfc3339) {
            return Err(BestEffortError::NotAllowlisted(change.field));
        }
    }
    if auth == Authorization::None {
        return Err(BestEffortError::Unauthorized);
    }
    let disclosure = Disclosure {
        effective_runtime_profile: RuntimeProfile::BEST_EFFORT.as_str().to_string(),
        fallback_decisions: proposed
            .iter()
            .map(|c| FallbackDecision {
                field: c.field,
                from_value: c.before.clone(),
                to_value: c.after.clone(),
                reason: c.reason.clone(),
            })
            .collect(),
    };
    let audit = proposed
        .iter()
        .map(|c| AuditRecord {
            request_id: request_id.to_string(),
            policy_revision,
            field: c.field,
            before: c.before.clone(),
            after: c.after.clone(),
            reason: c.reason.clone(),
            actor: actor.to_string(),
        })
        .collect();
    Ok((disclosure, audit))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn identity() -> RequestIdentity {
        RequestIdentity {
            model_id: "qwen3-4b".into(),
            graph_semantics: "v1".into(),
            tokenizer: "qwen3-bpe".into(),
            chat_template: "chatml".into(),
            requested_context_tokens: 4096,
            kv_cache_precision: "f16".into(),
            quantization: "q4_K_M".into(),
            numeric_policy: "certified".into(),
        }
    }

    fn candidate_from(identity: &RequestIdentity) -> Candidate {
        Candidate {
            model_id: identity.model_id.clone(),
            graph_semantics: identity.graph_semantics.clone(),
            tokenizer: identity.tokenizer.clone(),
            chat_template: identity.chat_template.clone(),
            context_limit_tokens: identity.requested_context_tokens,
            kv_cache_precision: identity.kv_cache_precision.clone(),
            quantization: identity.quantization.clone(),
            numeric_policy: identity.numeric_policy.clone(),
            placement: Placement::GpuOnly,
        }
    }

    #[test]
    fn exact_accepts_identical() {
        let id = identity();
        assert_eq!(
            evaluate(RuntimeProfile::EXACT, &id, &candidate_from(&id)),
            Decision::Accept
        );
    }

    #[test]
    fn exact_rejects_any_identity_change() {
        let id = identity();
        for mutate in [
            |c: &mut Candidate| c.model_id = "other".into(),
            |c: &mut Candidate| c.graph_semantics = "v2".into(),
            |c: &mut Candidate| c.tokenizer = "other".into(),
            |c: &mut Candidate| c.chat_template = "other".into(),
            |c: &mut Candidate| c.context_limit_tokens = 2048,
            |c: &mut Candidate| c.kv_cache_precision = "f8".into(),
            |c: &mut Candidate| c.quantization = "q8".into(),
            |c: &mut Candidate| c.numeric_policy = "relaxed".into(),
        ] {
            let mut c = candidate_from(&id);
            mutate(&mut c);
            assert!(
                matches!(
                    evaluate(RuntimeProfile::EXACT, &id, &c),
                    Decision::Reject(_)
                ),
                "{c:?}"
            );
        }
        // Larger context limit is not a reduction.
        let mut c = candidate_from(&id);
        c.context_limit_tokens = 8192;
        assert_eq!(evaluate(RuntimeProfile::EXACT, &id, &c), Decision::Accept);
    }

    #[test]
    fn performance_and_capacity_preserve_identity_but_may_change_placement() {
        let id = identity();
        let mut c = candidate_from(&id);
        c.placement = Placement::RamBacked;
        assert_eq!(
            evaluate(RuntimeProfile::PERFORMANCE, &id, &c),
            Decision::Accept
        );
        assert_eq!(
            evaluate(RuntimeProfile::CAPACITY, &id, &c),
            Decision::Accept
        );
        let mut bad = candidate_from(&id);
        bad.quantization = "q8".into();
        assert!(matches!(
            evaluate(RuntimeProfile::PERFORMANCE, &id, &bad),
            Decision::Reject(_)
        ));
        assert!(matches!(
            evaluate(RuntimeProfile::CAPACITY, &id, &bad),
            Decision::Reject(_)
        ));
        let mut low_ctx = candidate_from(&id);
        low_ctx.context_limit_tokens = 1024;
        assert!(matches!(
            evaluate(RuntimeProfile::CAPACITY, &id, &low_ctx),
            Decision::Reject(_)
        ));
    }

    #[test]
    fn best_effort_defers_to_allowlist() {
        let id = identity();
        assert_eq!(
            evaluate(RuntimeProfile::BEST_EFFORT, &id, &candidate_from(&id)),
            Decision::AllowlistRequired
        );
    }

    fn sample_allowlist() -> Allowlist {
        Allowlist::new(
            1,
            vec![
                AllowlistEntry {
                    field: AllowlistField::ContextLength,
                    min: Some(1024),
                    max: Some(4096),
                    permitted_values: vec![],
                    approver: "owner".into(),
                    rationale: "reduce context to fit VRAM".into(),
                    expiration: Some("2027-01-01T00:00:00Z".into()),
                    api_behavior: "context_length may be lowered".into(),
                },
                AllowlistEntry {
                    field: AllowlistField::KvCachePrecision,
                    min: None,
                    max: None,
                    permitted_values: vec!["f8".into()],
                    approver: "owner".into(),
                    rationale: "f8 KV cache on this model".into(),
                    expiration: None,
                    api_behavior: "kv_cache_precision may be f8".into(),
                },
                AllowlistEntry {
                    field: AllowlistField::Placement,
                    min: None,
                    max: None,
                    permitted_values: vec!["ram".into()],
                    approver: "owner".into(),
                    rationale: "RAM-backed placement".into(),
                    expiration: None,
                    api_behavior: "placement may be ram".into(),
                },
            ],
        )
    }

    #[test]
    fn allowlist_entry_validation() {
        assert!(sample_allowlist().validate().is_ok());
        let mut bad = sample_allowlist();
        bad.entries[0].approver = " ".into();
        assert!(bad.validate().is_err());
    }

    #[test]
    fn allowlist_range_and_expiration() {
        let al = sample_allowlist();
        let now = "2026-12-25T00:00:00Z";
        assert!(al.is_allowed(AllowlistField::ContextLength, "2048", now));
        assert!(!al.is_allowed(AllowlistField::ContextLength, "8192", now));
        assert!(!al.is_allowed(AllowlistField::ContextLength, "512", now));
        assert!(al.is_allowed(AllowlistField::KvCachePrecision, "f8", now));
        assert!(!al.is_allowed(AllowlistField::KvCachePrecision, "f32", now));
        // Expired entries fail closed.
        assert!(!al.is_allowed(
            AllowlistField::ContextLength,
            "2048",
            "2027-06-01T00:00:00Z"
        ));
    }

    #[test]
    fn prohibited_changes_structurally_absent() {
        // Even with entries for mutable fields, prohibited fields have no entry.
        let al = sample_allowlist();
        for field in PROHIBITED_FIELDS {
            assert!(al.entry(field).is_none(), "{field:?} must be absent");
            assert!(!al.is_allowed(field, "anything", "2026-12-25T00:00:00Z"));
        }
        assert!(al.is_allowed(AllowlistField::Placement, "ram", "2026-12-25T00:00:00Z"));
    }

    #[test]
    fn best_effort_fail_closed_when_not_allowlisted() {
        let al = sample_allowlist();
        let proposed = vec![ProposedChange {
            field: AllowlistField::KvCachePrecision,
            before: "f16".into(),
            after: "f32".into(),
            reason: "test".into(),
        }];
        assert_eq!(
            apply_best_effort(
                &proposed,
                Authorization::RequestLevel,
                &al,
                "2026-12-25T00:00:00Z",
                "r1",
                1,
                "alice"
            ),
            Err(BestEffortError::NotAllowlisted(
                AllowlistField::KvCachePrecision
            ))
        );
    }

    #[test]
    fn best_effort_requires_authorization() {
        let al = sample_allowlist();
        let proposed = vec![ProposedChange {
            field: AllowlistField::KvCachePrecision,
            before: "f16".into(),
            after: "f8".into(),
            reason: "fit VRAM".into(),
        }];
        assert_eq!(
            apply_best_effort(
                &proposed,
                Authorization::None,
                &al,
                "2026-12-25T00:00:00Z",
                "r1",
                1,
                "alice"
            ),
            Err(BestEffortError::Unauthorized)
        );
    }

    #[test]
    fn best_effort_discloses_and_audits() {
        let al = sample_allowlist();
        let proposed = vec![
            ProposedChange {
                field: AllowlistField::ContextLength,
                before: "4096".into(),
                after: "2048".into(),
                reason: "fit VRAM".into(),
            },
            ProposedChange {
                field: AllowlistField::KvCachePrecision,
                before: "f16".into(),
                after: "f8".into(),
                reason: "fit VRAM".into(),
            },
        ];
        let (disclosure, audit) = apply_best_effort(
            &proposed,
            Authorization::PolicyLevel,
            &al,
            "2026-12-25T00:00:00Z",
            "req-1",
            7,
            "alice",
        )
        .unwrap();
        assert_eq!(disclosure.effective_runtime_profile, "BEST_EFFORT");
        assert_eq!(disclosure.fallback_decisions.len(), 2);
        assert_eq!(audit.len(), 2);
        assert_eq!(audit[0].request_id, "req-1");
        assert_eq!(audit[0].policy_revision, 7);
        assert_eq!(audit[0].before, "4096");
        assert_eq!(audit[0].after, "2048");
        assert_eq!(audit[0].actor, "alice");
    }
}
