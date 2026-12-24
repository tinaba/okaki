//! Supervisor contract + restart-policy integration tests against the
//! fake engine binary (M2 exit criteria, design §10.2/§10.4).

use okaki_supervisor::audit::RecordingSink;
use okaki_supervisor::*;
use std::path::PathBuf;
use std::sync::Arc;
use std::time::Duration;

fn fake_bin() -> PathBuf {
    PathBuf::from(env!("CARGO_BIN_EXE_fake-engine"))
}

fn tmp(name: &str) -> PathBuf {
    let dir = std::env::temp_dir()
        .join("okaki-supervisor-tests")
        .join(name);
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    dir
}

fn fast_config(name: &str) -> SupervisorConfig {
    SupervisorConfig {
        binary_path: fake_bin(),
        matrix_path: PathBuf::from("/dev/null"),
        lease_path: tmp(name).join("engine.lease"),
        heartbeat_interval: Duration::from_millis(200),
        health_call_timeout: Duration::from_millis(500),
        miss_deadline: Duration::from_millis(1500),
        boot_timeout: Duration::from_secs(15),
        restart_window: Duration::from_secs(900),
        restart_budget: 3,
        backoff_initial: Duration::from_millis(50),
        backoff_max: Duration::from_millis(200),
        graceful_stop_timeout: Duration::from_secs(5),
        model_call_timeout: Duration::from_secs(10),
        extra_env: Vec::new(),
    }
}

async fn wait_for<T>(timeout: Duration, mut poll: impl FnMut() -> Option<T>) -> Option<T> {
    let start = std::time::Instant::now();
    while start.elapsed() < timeout {
        if let Some(v) = poll() {
            return Some(v);
        }
        tokio::time::sleep(Duration::from_millis(25)).await;
    }
    None
}

#[tokio::test(flavor = "multi_thread")]
async fn boots_engine_reaches_ready_and_stops_gracefully() {
    let sink = RecordingSink::default();
    let sup = Supervisor::start(fast_config("healthy"), Arc::new(sink.clone())).await;

    let ready = wait_for(Duration::from_secs(15), || {
        sup.status_snapshot()
            .filter(|s| s.is_ready(now_unix_ms(), 2000))
    })
    .await;
    let status = ready.expect("engine should reach READY");
    assert!(status.pid.is_some());
    assert!(status.port.is_some());

    // Barrier: `stop()` sends SHUTDOWN and then joins the supervisor task, so
    // every status write and audit event has completed by the time it returns.
    // Asserting after the join is what makes the checks below deterministic;
    // polling the status instead would race the supervisor's final writes.
    sup.stop().await;
    let final_status = sup.status().await;
    assert_eq!(final_status.phase, SupervisorPhase::Stopped);
    // Planned stop must not produce crash or quarantine events.
    assert!(
        final_status.last_crash.is_none(),
        "healthy stop recorded a crash: {:?}",
        final_status.last_crash
    );
    assert!(
        !sink.contains_code(okaki_errors::codes::OKK_ENG_CRASH),
        "healthy stop recorded OKK-ENG-CRASH; events: {:?}",
        sink.events()
    );
    assert!(final_status.quarantine_reason.is_none());
}

#[tokio::test(flavor = "multi_thread")]
async fn compat_fail_closed_engine_is_never_ready() {
    let mut cfg = fast_config("compat");
    cfg.extra_env = vec![("OKAKI_FAKE_MODE".into(), "compat".into())];
    let sink = RecordingSink::default();
    let sup = Supervisor::start(cfg, Arc::new(sink.clone())).await;

    let up = wait_for(Duration::from_secs(15), || {
        sup.status_snapshot()
            .filter(|s| s.phase == SupervisorPhase::Running && s.snapshot.is_some())
    })
    .await
    .expect("fake engine should boot");
    assert_eq!(
        up.snapshot.clone().unwrap().health_state,
        okaki_proto::engine::v1::EngineState::CompatFailClosed as i32
    );
    assert!(!up.is_ready(now_unix_ms(), 2000));
    sup.stop().await;
}

#[tokio::test(flavor = "multi_thread")]
async fn missed_heartbeats_are_treated_as_hang() {
    let mut cfg = fast_config("hang");
    cfg.extra_env = vec![("OKAKI_FAKE_MODE".into(), "hang".into())];
    cfg.miss_deadline = Duration::from_millis(600);
    let sink = RecordingSink::default();
    let sup = Supervisor::start(cfg, Arc::new(sink.clone())).await;

    let hung = wait_for(Duration::from_secs(20), || {
        sup.status_snapshot()
            .and_then(|s| s.last_crash)
            .and_then(|c| (c.kind == CrashKind::Hang).then_some(()))
    })
    .await;
    assert!(hung.is_some(), "supervisor should detect the hang");
    assert!(sink.contains_code(okaki_errors::codes::OKK_ENG_HANG));
    sup.stop().await;
}

#[tokio::test(flavor = "multi_thread")]
async fn crash_loop_is_quarantined_and_reset_clears_it() {
    let mut cfg = fast_config("budget");
    cfg.extra_env = vec![("OKAKI_FAKE_MODE".into(), "crash_after:50".into())];
    cfg.restart_budget = 2;
    let sink = RecordingSink::default();
    let sup = Supervisor::start(cfg, Arc::new(sink.clone())).await;

    // Barrier: `AuditSink` records an event before it publishes the state that
    // makes it observable, so observing Quarantined already implies the crash
    // code reached the sink. Waiting on the state and asserting on the sink
    // right after is ordered; the message below names what *was* recorded, so
    // a future ordering break shows the unexpected code instead of a bare
    // "assertion failed".
    let quarantined = wait_for(Duration::from_secs(20), || {
        sup.status_snapshot()
            .filter(|s| s.phase == SupervisorPhase::Quarantined)
    })
    .await
    .expect("kill loop must be quarantined within budget");
    assert_eq!(quarantined.restart_count, 1);
    assert!(
        sink.contains_code(okaki_errors::codes::OKK_ENG_CRASH),
        "quarantined without OKK-ENG-CRASH; recorded events: {:?}",
        sink.events()
    );

    // Operator reset clears quarantine; the budget makes it quarantine again,
    // with an incremented restart count proving the reset was processed.
    sup.reset().await;
    let after = wait_for(Duration::from_secs(20), || {
        sup.status_snapshot()
            .filter(|s| s.phase == SupervisorPhase::Quarantined && s.restart_count >= 2)
    })
    .await
    .expect("post-reset restarts should re-quarantine");
    assert!(after.quarantine_reason.is_some());
    sup.stop().await;
}

#[tokio::test(flavor = "multi_thread")]
async fn missing_binary_never_spawns_and_is_audited() {
    let mut cfg = fast_config("missing");
    cfg.binary_path = tmp("missing").join("no-such-engine");
    let sink = RecordingSink::default();
    let sup = Supervisor::start(cfg, Arc::new(sink.clone())).await;

    let quarantined = wait_for(Duration::from_secs(5), || {
        sup.status_snapshot()
            .filter(|s| s.phase == SupervisorPhase::Quarantined)
    })
    .await
    .expect("missing binary should halt the supervisor into quarantine");
    assert_eq!(
        quarantined.last_error_code,
        Some(okaki_errors::codes::OKK_ENG_BINARY_MISSING)
    );
    assert!(quarantined.last_crash.is_none());
    assert!(sink.contains_code(okaki_errors::codes::OKK_ENG_BINARY_MISSING));
    sup.stop().await;
}

#[tokio::test(flavor = "multi_thread")]
async fn load_and_unload_reach_the_running_engine() {
    let sink = RecordingSink::default();
    let sup = Supervisor::start(fast_config("model-calls"), Arc::new(sink.clone())).await;
    wait_for(Duration::from_secs(15), || {
        sup.status_snapshot()
            .filter(|s| s.is_ready(now_unix_ms(), 2000))
    })
    .await
    .expect("engine should reach READY");

    // The fake engine answers Load/Unload with UNIMPLEMENTED; receiving that
    // typed status proves the call travelled through the command channel to
    // the live engine connection with the instance token intact (PR-064).
    let locator = ModelLocator {
        registry_id: "org/model@rev".to_string(),
        file_path: std::path::PathBuf::from("/nonexistent/model.gguf"),
        digest_sha256: "a".repeat(64),
    };
    let err = sup
        .load_model("plan-1", "digest-1", &locator)
        .await
        .expect_err("fake engine does not implement Load");
    assert_eq!(err.code(), tonic::Code::Unimplemented);
    let err = sup
        .unload_model("plan-1")
        .await
        .expect_err("fake engine does not implement Unload");
    assert_eq!(err.code(), tonic::Code::Unimplemented);
    sup.stop().await;
}

#[tokio::test(flavor = "multi_thread")]
async fn successful_load_and_unload_track_the_vram_holder() {
    let mut cfg = fast_config("load-ok-holder");
    cfg.extra_env = vec![("OKAKI_FAKE_MODE".into(), "load-ok".into())];
    let sup = Supervisor::start(cfg, Arc::new(RecordingSink::default())).await;
    wait_for(Duration::from_secs(15), || {
        sup.status_snapshot()
            .filter(|s| s.is_ready(now_unix_ms(), 2000))
    })
    .await
    .expect("engine should reach READY");
    assert_eq!(sup.status_snapshot().unwrap().loaded_model, None);

    let locator = ModelLocator {
        registry_id: "org/model@rev".to_string(),
        file_path: std::path::PathBuf::from("/nonexistent/model.gguf"),
        digest_sha256: "a".repeat(64),
    };
    let revision = sup
        .load_model("plan-1", "digest-1", &locator)
        .await
        .expect("load-ok fake engine accepts the load");
    assert_eq!(revision, "org/model@rev");
    // Poll: the status write follows the reply only if the supervisor
    // wrote before replying; wait_for makes the assertion race-free either way.
    let held = wait_for(Duration::from_secs(5), || {
        sup.status_snapshot()
            .filter(|s| s.loaded_model.as_deref() == Some("org/model@rev"))
            .map(|_| ())
    })
    .await;
    assert!(
        held.is_some(),
        "successful load must record the VRAM holder"
    );

    sup.unload_model("plan-1").await.expect("unload succeeds");
    let cleared = wait_for(Duration::from_secs(5), || {
        sup.status_snapshot()
            .filter(|s| s.loaded_model.is_none())
            .map(|_| ())
    })
    .await;
    assert!(
        cleared.is_some(),
        "successful unload must clear the VRAM holder"
    );
    sup.stop().await;
}

#[tokio::test(flavor = "multi_thread")]
async fn load_and_unload_fail_closed_while_quarantined() {
    let mut cfg = fast_config("quarantined-model-calls");
    cfg.binary_path = tmp("quarantined-model-calls").join("no-such-engine");
    let sup = Supervisor::start(cfg, Arc::new(RecordingSink::default())).await;
    wait_for(Duration::from_secs(5), || {
        sup.status_snapshot()
            .filter(|s| s.phase == SupervisorPhase::Quarantined)
    })
    .await
    .expect("missing binary should halt into quarantine");

    let locator = ModelLocator {
        registry_id: "org/model@rev".to_string(),
        file_path: std::path::PathBuf::from("/nonexistent/model.gguf"),
        digest_sha256: "a".repeat(64),
    };
    let err = sup
        .load_model("plan-1", "digest-1", &locator)
        .await
        .expect_err("load must be refused without a running engine");
    assert_eq!(err.code(), tonic::Code::FailedPrecondition);
    let err = sup
        .unload_model("plan-1")
        .await
        .expect_err("unload must be refused without a running engine");
    assert_eq!(err.code(), tonic::Code::FailedPrecondition);
    sup.stop().await;
}
