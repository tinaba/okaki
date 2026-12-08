//! Audit events emitted by the supervisor (design §10.5, OBS-006).
//!
//! The control plane supplies a sink backed by its `AuditStore`; keeping the
//! sink abstract here lets tests assert exactly which registry codes fire.

use std::sync::{Arc, Mutex};

/// Receives engine lifecycle audit events. Codes are the stable registry
/// strings from `schema/errors.yaml` (via `okaki_errors::codes`).
///
/// ## Publication order
///
/// An event is **always recorded before** the status transition that makes it
/// observable. A caller that observes a status implying "something happened"
/// is therefore guaranteed to observe the matching event, and tests may assert
/// on the sink once the state is visible without a second barrier. The reverse
/// order — publishing state first and auditing afterwards — is a defect: it
/// lets an observer conclude from a state change that an event exists when the
/// write has not landed yet.
pub trait AuditSink: Send + Sync {
    fn audit(&self, code: &str, message: &str);
}

/// Test sink that records every event in memory.
#[derive(Clone, Default)]
pub struct RecordingSink(pub Arc<Mutex<Vec<(String, String)>>>);

impl AuditSink for RecordingSink {
    fn audit(&self, code: &str, message: &str) {
        self.0
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .push((code.to_string(), message.to_string()));
    }
}

impl RecordingSink {
    pub fn events(&self) -> Vec<(String, String)> {
        self.0.lock().unwrap_or_else(|e| e.into_inner()).clone()
    }

    pub fn contains_code(&self, code: &str) -> bool {
        self.events().iter().any(|(c, _)| c == code)
    }
}

/// Silent sink for callers that do not persist audit events.
pub struct NullSink;

impl AuditSink for NullSink {
    fn audit(&self, _code: &str, _message: &str) {}
}
