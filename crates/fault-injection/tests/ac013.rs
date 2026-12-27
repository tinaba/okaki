use okaki_errors::codes;
use okaki_fault_injection::{EngineState, Fault, Harness, RequestState};

fn harness_with_requests(ids: &[&str]) -> Harness {
    let mut h = Harness::new();
    h.recoverable_resources = vec!["kv-cache".into(), "lease".into()];
    for id in ids {
        h.dispatch(*id).unwrap();
    }
    h
}

fn settled_states(h: &Harness) -> Vec<(String, RequestState)> {
    h.settled
        .iter()
        .map(|r| (r.id.clone(), r.state.clone()))
        .collect()
}

#[test]
fn kill_preserves_control_plane_and_fails_in_flight_with_stable_code() {
    let mut h = harness_with_requests(&["req-1", "req-2"]);
    h.inject(Fault::Kill);
    assert_eq!(h.engine, EngineState::Dead);
    assert!(
        h.control_plane_alive,
        "RT-COMP-006: control plane survives worker death"
    );
    assert!(h.healthz());
    assert!(
        h.recoverable_resources.is_empty(),
        "worker resources released"
    );
    assert_eq!(
        settled_states(&h),
        vec![
            (
                "req-1".into(),
                RequestState::Failed(codes::OKK_ENG_CRASH.into())
            ),
            (
                "req-2".into(),
                RequestState::Failed(codes::OKK_ENG_CRASH.into())
            ),
        ]
    );
}

#[test]
fn hang_fails_in_flight_with_hang_code_and_health_still_answers() {
    let mut h = harness_with_requests(&["req-1"]);
    h.inject(Fault::Hang);
    assert_eq!(h.engine, EngineState::Dead);
    assert!(
        h.healthz(),
        "health answers from cached snapshot while engine hung"
    );
    assert_eq!(
        settled_states(&h),
        vec![(
            "req-1".into(),
            RequestState::Failed(codes::OKK_ENG_HANG.into())
        )]
    );
    assert_eq!(h.readyz(), "not_ready");
}

#[test]
fn driver_version_spoof_fails_closed_and_disables_loads() {
    let mut h = harness_with_requests(&["req-1"]);
    h.inject(Fault::DriverVersionSpoof {
        reported: 520,
        certified_minimum: 570,
    });
    assert_eq!(h.engine, EngineState::CompatFailClosed);
    assert!(!h.model_loads_enabled);
    assert!(h.control_plane_alive);
    assert_eq!(
        settled_states(&h),
        vec![(
            "req-1".into(),
            RequestState::Failed(codes::OKK_ENG_MODEL_CALL_FAILED.into())
        )]
    );
}

#[test]
fn driver_version_at_minimum_stays_ready() {
    let mut h = harness_with_requests(&["req-1"]);
    h.inject(Fault::DriverVersionSpoof {
        reported: 570,
        certified_minimum: 570,
    });
    assert_eq!(h.engine, EngineState::Ready);
    assert!(h.model_loads_enabled);
    h.complete("req-1").unwrap();
}

#[test]
fn revalidate_driver_after_drift_fails_closed() {
    let mut h = Harness::new();
    h.reported_driver_version = 520;
    assert_eq!(h.revalidate_driver(), EngineState::CompatFailClosed);
    assert!(h.control_plane_alive);
}

#[test]
fn disk_full_staging_rejected_by_precheck_gate() {
    let mut h = Harness::new();
    h.inject(Fault::DiskFull);
    assert_eq!(
        h.stage(1_000_000),
        Err(vec![codes::OKK_MDL_CAPACITY_INSUFFICIENT.to_string()])
    );
    h.free_capacity_bytes = 1_000_000_000;
    assert!(h.stage(1_000_000).is_ok());
}

#[test]
fn oom_kills_worker_but_not_control_plane() {
    let mut h = harness_with_requests(&["req-1"]);
    h.inject(Fault::Oom);
    assert_eq!(h.engine, EngineState::Dead);
    assert!(h.control_plane_alive);
    assert_eq!(
        settled_states(&h),
        vec![(
            "req-1".into(),
            RequestState::Failed(codes::OKK_ENG_CRASH.into())
        )]
    );
}

#[test]
fn restart_does_not_auto_resume_in_flight_requests() {
    let mut h = harness_with_requests(&["req-1"]);
    h.inject(Fault::Kill);
    h.restart();
    assert_eq!(h.engine, EngineState::Ready);
    assert_eq!(
        settled_states(&h),
        vec![(
            "req-1".into(),
            RequestState::Failed(codes::OKK_ENG_CRASH.into())
        )]
    );
    h.dispatch("req-2").unwrap();
    h.complete("req-2").unwrap();
    assert_eq!(h.settled.last().unwrap().state, RequestState::Completed);
}

#[test]
fn complete_while_ready_succeeds() {
    let mut h = harness_with_requests(&["req-1"]);
    h.complete("req-1").unwrap();
    assert_eq!(h.settled[0].state, RequestState::Completed);
}

#[test]
fn no_false_success_after_any_worker_fault() {
    for fault in [Fault::Kill, Fault::Hang, Fault::Oom] {
        let mut h = harness_with_requests(&["req-1"]);
        h.inject(fault);
        assert!(
            !h.settled.iter().any(|r| r.state == RequestState::Completed),
            "request reported successful after fault"
        );
    }
}

#[test]
fn dispatch_fails_closed_while_engine_not_ready() {
    let mut h = Harness::new();
    h.inject(Fault::Kill);
    assert!(h.dispatch("late").is_err());
}
