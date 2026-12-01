//! Restart budget + backoff policy (design §10.2, TF-03, EE-02).

use std::time::{Duration, Instant};

/// Sliding-window crash ledger: quarantines once `budget` crashes land inside
/// `window`. Events older than the window are pruned, so a long healthy run
/// restores the full budget.
#[derive(Clone, Debug)]
pub struct CrashLedger {
    window: Duration,
    budget: u32,
    events: Vec<Instant>,
}

impl CrashLedger {
    pub fn new(window: Duration, budget: u32) -> Self {
        Self {
            window,
            budget,
            events: Vec::new(),
        }
    }

    /// Record a crash and report whether the budget is now exhausted.
    pub fn register_crash(&mut self, now: Instant) -> bool {
        self.events
            .retain(|t| now.saturating_duration_since(*t) < self.window);
        self.events.push(now);
        self.events.len() as u32 >= self.budget
    }

    pub fn count_in_window(&self, now: Instant) -> u32 {
        self.events
            .iter()
            .filter(|t| now.saturating_duration_since(**t) < self.window)
            .count() as u32
    }

    pub fn reset(&mut self) {
        self.events.clear();
    }
}

/// Exponential backoff capped at `max`, doubling per consecutive failure
/// (design §10.2: starts at 1 s).
pub fn backoff(initial: Duration, attempt: u32, max: Duration) -> Duration {
    let doubled = initial.saturating_mul(1u32 << attempt.min(10));
    if doubled > max || doubled.is_zero() {
        max
    } else {
        doubled
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn quarantines_when_budget_exhausted_in_window() {
        let start = Instant::now();
        let mut ledger = CrashLedger::new(Duration::from_secs(900), 3);
        assert!(!ledger.register_crash(start));
        assert!(!ledger.register_crash(start + Duration::from_secs(1)));
        assert!(ledger.register_crash(start + Duration::from_secs(2)));
    }

    #[test]
    fn old_crashes_leave_the_window() {
        let start = Instant::now();
        let mut ledger = CrashLedger::new(Duration::from_secs(900), 3);
        ledger.register_crash(start);
        ledger.register_crash(start + Duration::from_secs(1));
        let late = start + Duration::from_secs(901);
        assert!(!ledger.register_crash(late));
        assert_eq!(ledger.count_in_window(late), 1);
    }

    #[test]
    fn reset_clears_the_ledger() {
        let start = Instant::now();
        let mut ledger = CrashLedger::new(Duration::from_secs(900), 2);
        assert!(!ledger.register_crash(start));
        assert!(ledger.register_crash(start + Duration::from_secs(1)));
        ledger.reset();
        assert!(!ledger.register_crash(start + Duration::from_secs(2)));
    }

    #[test]
    fn backoff_doubles_and_caps() {
        let one = Duration::from_secs(1);
        let cap = Duration::from_secs(30);
        assert_eq!(backoff(one, 0, cap), one);
        assert_eq!(backoff(one, 1, cap), Duration::from_secs(2));
        assert_eq!(backoff(one, 5, cap), Duration::from_secs(32).min(cap));
        assert_eq!(backoff(one, 10, cap), cap);
    }
}
