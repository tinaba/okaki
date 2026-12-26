//! Engine process supervisor (design §10.2, §10.4; PR-016..PR-022).
//!
//! Owns the `okaki-engine` child process: bootstrap via stdin (instance
//! token + matrix path), bound-port handshake over stdout, gRPC health
//! heartbeats with a cached snapshot, crash/hang detection, exponential
//! backoff with a sliding-window restart budget, and quarantine until an
//! operator reset (PB-03..PB-08).

pub mod audit;
pub mod lease;
pub mod policy;

pub use audit::{AuditSink, NullSink, RecordingSink};
pub use lease::LeaseRecord;

use okaki_errors::codes;
use okaki_proto::engine::v1 as pb;
use pb::diagnostics_client::DiagnosticsClient;
use pb::lifecycle_client::LifecycleClient;
use policy::{backoff, CrashLedger};
use std::path::PathBuf;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};
use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
use tokio::process::{Child, Command};
use tokio::sync::{mpsc, oneshot, Mutex, RwLock};
use tonic::metadata::MetadataValue;
use tonic::transport::{Channel, Endpoint};
use tonic::Request;

const C_START: &str = codes::OKK_ENG_START_FAILED;

/// Metadata key the engine requires on every RPC (engine/README.md).
pub const INSTANCE_TOKEN_HEADER: &str = "x-okaki-instance-token";

/// Tunables for one supervised engine instance.
#[derive(Clone, Debug)]
pub struct SupervisorConfig {
    pub binary_path: PathBuf,
    pub matrix_path: PathBuf,
    pub lease_path: PathBuf,
    pub heartbeat_interval: Duration,
    pub health_call_timeout: Duration,
    pub miss_deadline: Duration,
    pub boot_timeout: Duration,
    pub restart_window: Duration,
    pub restart_budget: u32,
    pub backoff_initial: Duration,
    pub backoff_max: Duration,
    pub graceful_stop_timeout: Duration,
    /// Cap on one model Load/Unload RPC: digest verification of a large model
    /// file happens inside the engine's Load call (PR-064).
    pub model_call_timeout: Duration,
    /// Extra environment variables for the child (fake-engine tests, proxies).
    pub extra_env: Vec<(String, String)>,
}

impl Default for SupervisorConfig {
    fn default() -> Self {
        Self {
            binary_path: PathBuf::from("okaki-engine"),
            matrix_path: PathBuf::from("compatibility.yaml"),
            lease_path: PathBuf::from("okaki/engine.lease"),
            heartbeat_interval: Duration::from_secs(1),
            health_call_timeout: Duration::from_secs(2),
            miss_deadline: Duration::from_secs(5),
            boot_timeout: Duration::from_secs(60),
            restart_window: Duration::from_secs(900),
            restart_budget: 3,
            backoff_initial: Duration::from_secs(1),
            backoff_max: Duration::from_secs(30),
            graceful_stop_timeout: Duration::from_secs(10),
            model_call_timeout: Duration::from_secs(300),
            extra_env: Vec::new(),
        }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum SupervisorPhase {
    #[default]
    Idle,
    Booting,
    Running,
    Quarantined,
    Stopping,
    Stopped,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CrashKind {
    /// Exited before publishing its bound port (design: OKK-ENG-START-FAILED).
    StartFailed,
    /// Handshake rejected or the gRPC boundary was unusable.
    HandshakeRejected,
    /// Heartbeat missed past the deadline; supervisor killed it (OKK-ENG-HANG).
    Hang,
    /// Plain unexpected exit (OKK-ENG-CRASH).
    Crash,
}

impl CrashKind {
    /// Stable registry code (`schema/errors.yaml`) for this crash kind, so
    /// the status surface reports the same code the audit log records
    /// (RT-ADMGT-004).
    pub fn code(self) -> &'static str {
        match self {
            CrashKind::StartFailed | CrashKind::HandshakeRejected => {
                okaki_errors::codes::OKK_ENG_START_FAILED
            }
            CrashKind::Hang => okaki_errors::codes::OKK_ENG_HANG,
            CrashKind::Crash => okaki_errors::codes::OKK_ENG_CRASH,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct LastCrash {
    pub kind: CrashKind,
    pub exit_code: Option<i32>,
    pub unix_ms: u64,
}

/// Latest engine snapshot cached by the supervisor so the control plane can
/// answer diagnostics while the engine is dead (OBS-005, EE-01).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CachedSnapshot {
    pub health_state: i32,
    pub compat_decision: String,
    // Selected implementation route per operation class, as reported by the
    // engine's diag-routes reporter (RT-OP-006). Cached so control-plane
    // diagnostics can answer route questions with a dead engine (OBS-005).
    pub active_routes: Vec<String>,
    pub snapshot_unix_ms: u64,
    pub last_heartbeat_unix_ms: u64,
    pub fetched_unix_ms: u64,
    // NVML values from the latest snapshot (design Appendix A), cached so
    // the control plane can serve GPU metrics with a dead engine.
    pub gpu_temperature_c: u32,
    pub gpu_power_milliwatts: u32,
    pub vram_free_bytes: u64,
}

impl CachedSnapshot {
    pub fn from_engine(s: pb::EngineSnapshot, fetched_unix_ms: u64) -> Self {
        let health = s.health.as_ref();
        Self {
            health_state: health
                .map(|h| h.state)
                .unwrap_or(pb::EngineState::Unspecified as i32),
            compat_decision: health
                .map(|h| h.compat_decision.clone())
                .unwrap_or_default(),
            // Cached so control-plane diagnostics can answer route questions
            // with a dead engine (OBS-005).
            active_routes: health.map(|h| h.active_routes.clone()).unwrap_or_default(),
            snapshot_unix_ms: s.snapshot_unix_ms,
            last_heartbeat_unix_ms: s.last_heartbeat_unix_ms,
            fetched_unix_ms,
            gpu_temperature_c: health
                .and_then(|h| h.nvml.as_ref())
                .map(|n| n.temperature_celsius)
                .unwrap_or_default(),
            gpu_power_milliwatts: health
                .and_then(|h| h.nvml.as_ref())
                .map(|n| n.power_usage_milliwatts)
                .unwrap_or_default(),
            vram_free_bytes: health
                .and_then(|h| h.nvml.as_ref())
                .map(|n| n.free_memory_bytes)
                .unwrap_or_default(),
        }
    }
}

#[derive(Clone, Debug, Default)]
pub struct EngineStatus {
    pub phase: SupervisorPhase,
    pub pid: Option<u32>,
    pub port: Option<u16>,
    pub restart_count: u32,
    pub last_crash: Option<LastCrash>,
    pub quarantine_reason: Option<String>,
    pub last_error_code: Option<&'static str>,
    pub snapshot: Option<CachedSnapshot>,
    /// Registry ID of the model currently held in VRAM, if any. Set on a
    /// successful `LoadModel` and cleared on unload or when the engine dies
    /// (design §5.2 PB-07 VRAM holder).
    pub loaded_model: Option<String>,
}

impl EngineStatus {
    /// Ready means RUNNING with a READY engine state and a snapshot no older
    /// than `max_age_ms` (readiness never invents freshness).
    pub fn is_ready(&self, now_unix_ms: u64, max_age_ms: u64) -> bool {
        self.phase == SupervisorPhase::Running
            && self.snapshot.as_ref().is_some_and(|s| {
                s.health_state == pb::EngineState::Ready as i32
                    && now_unix_ms.saturating_sub(s.fetched_unix_ms) <= max_age_ms
            })
    }

    /// Age of the cached snapshot in milliseconds, or `None` when no
    /// snapshot has been fetched yet.
    pub fn snapshot_age_ms(&self, now_unix_ms: u64) -> Option<u64> {
        self.snapshot
            .as_ref()
            .map(|s| now_unix_ms.saturating_sub(s.fetched_unix_ms))
    }

    /// Whether the cached snapshot is no older than `max_age_ms`; `false`
    /// when no snapshot exists.
    pub fn snapshot_fresh(&self, now_unix_ms: u64, max_age_ms: u64) -> bool {
        self.snapshot_age_ms(now_unix_ms)
            .is_some_and(|age| age <= max_age_ms)
    }
}

pub fn now_unix_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_millis() as u64
}

/// The OD-12 model locator (design §16): registry identity, the absolute
/// file path resolved from it, and the model file's SHA-256. The digest —
/// not the path — is what the engine trusts; both travel on the same Load
/// call (RT-COMP-007, RT-MEM-001).
#[derive(Clone, Debug)]
pub struct ModelLocator {
    pub registry_id: String,
    pub file_path: PathBuf,
    pub digest_sha256: String,
}

#[derive(Debug)]
enum CommandMsg {
    Reset,
    Shutdown,
    /// Issue `Lifecycle.Load` to the running engine (PR-064, OD-12); the
    /// reply carries the engine's `model_revision` or the typed RPC status.
    LoadModel {
        request: pb::LoadRequest,
        reply: oneshot::Sender<Result<String, tonic::Status>>,
    },
    /// Issue `Lifecycle.Unload` to the running engine (PR-064).
    UnloadModel {
        plan_id: String,
        reply: oneshot::Sender<Result<(), tonic::Status>>,
    },
}

type StderrTail = Arc<Mutex<Vec<String>>>;

struct Inner {
    config: SupervisorConfig,
    sink: Arc<dyn AuditSink>,
    status: RwLock<EngineStatus>,
    cmd_tx: mpsc::UnboundedSender<CommandMsg>,
    join: Mutex<Option<tokio::task::JoinHandle<()>>>,
    stderr_tail: StderrTail,
}

/// Handle to a running supervisor loop; cheap to clone.
#[derive(Clone)]
pub struct Supervisor {
    inner: Arc<Inner>,
}

impl Supervisor {
    /// Spawn the supervisor task. The engine is reaped/booted asynchronously;
    /// poll `status()` for progress.
    pub async fn start(config: SupervisorConfig, sink: Arc<dyn AuditSink>) -> Self {
        let (cmd_tx, cmd_rx) = mpsc::unbounded_channel();
        let inner = Arc::new(Inner {
            config,
            sink,
            status: RwLock::new(EngineStatus::default()),
            cmd_tx,
            join: Mutex::new(None),
            stderr_tail: Arc::new(Mutex::new(Vec::new())),
        });
        let me = inner.clone();
        let task = tokio::spawn(async move {
            Supervisor { inner: me }.run(cmd_rx).await;
        });
        *inner.join.lock().await = Some(task);
        Self { inner }
    }

    pub async fn status(&self) -> EngineStatus {
        self.inner.status.read().await.clone()
    }

    /// Non-blocking status read; `None` while the status is write-locked.
    pub fn status_snapshot(&self) -> Option<EngineStatus> {
        self.inner.status.try_read().map(|s| s.clone()).ok()
    }

    /// Operator reset (design §10.2): clears quarantine and restart budget.
    pub async fn reset(&self) {
        let _ = self.inner.cmd_tx.send(CommandMsg::Reset);
    }

    /// Issue `Lifecycle.Load` for an admitted model (PR-064; OD-12 locator,
    /// design §16). The control plane resolves the registry ID to an absolute
    /// file path and passes the SHA-256 on the same call; the engine — never
    /// the control plane — decides whether the locator is trustworthy after
    /// verifying the digest (RT-ADM-006, RT-MOD-005). Fails closed with
    /// `FAILED_PRECONDITION` when the engine is not running, and propagates
    /// the engine's typed RPC status otherwise.
    // tonic::Status is large by upstream API shape; same allow as the
    // interceptor helpers below and `fake_engine`.
    #[allow(clippy::result_large_err)]
    pub async fn load_model(
        &self,
        plan_id: &str,
        plan_digest: &str,
        locator: &ModelLocator,
    ) -> Result<String, tonic::Status> {
        let (reply, completed) = oneshot::channel();
        let request = pb::LoadRequest {
            plan_id: plan_id.to_string(),
            plan_digest: plan_digest.to_string(),
            model_registry_id: locator.registry_id.clone(),
            model_digest_sha256: locator.digest_sha256.clone(),
            model_file_path: locator.file_path.to_string_lossy().into_owned(),
        };
        self.inner
            .cmd_tx
            .send(CommandMsg::LoadModel { request, reply })
            .map_err(|_| {
                tonic::Status::unavailable("supervisor loop has exited; load not issued")
            })?;
        completed
            .await
            .map_err(|_| tonic::Status::unavailable("supervisor loop dropped the load command"))?
    }

    /// Issue `Lifecycle.Unload` for a loaded plan (PR-064). Same fail-closed
    /// and status-propagation rules as [`Supervisor::load_model`].
    #[allow(clippy::result_large_err)]
    pub async fn unload_model(&self, plan_id: &str) -> Result<(), tonic::Status> {
        let (reply, completed) = oneshot::channel();
        self.inner
            .cmd_tx
            .send(CommandMsg::UnloadModel {
                plan_id: plan_id.to_string(),
                reply,
            })
            .map_err(|_| {
                tonic::Status::unavailable("supervisor loop has exited; unload not issued")
            })?;
        completed
            .await
            .map_err(|_| tonic::Status::unavailable("supervisor loop dropped the unload command"))?
    }

    /// Graceful shutdown: engine first (SHUTDOWN + wait, kill on timeout);
    /// returns once the supervisor loop has exited (PR-021 ordering).
    pub async fn stop(&self) {
        let _ = self.inner.cmd_tx.send(CommandMsg::Shutdown);
        if let Some(handle) = self.inner.join.lock().await.take() {
            let _ = handle.await;
        }
    }

    async fn set(&self, update: impl FnOnce(&mut EngineStatus)) {
        update(&mut *self.inner.status.write().await);
    }

    async fn run(&self, mut cmd_rx: mpsc::UnboundedReceiver<CommandMsg>) {
        lease::reap_orphan(&self.inner.config.lease_path, self.inner.sink.as_ref());
        let mut ledger = CrashLedger::new(
            self.inner.config.restart_window,
            self.inner.config.restart_budget,
        );

        loop {
            if self.status().await.phase == SupervisorPhase::Quarantined {
                match cmd_rx.recv().await {
                    Some(CommandMsg::Reset) => {
                        self.set(|s| {
                            s.quarantine_reason = None;
                            s.last_error_code = None;
                            s.phase = SupervisorPhase::Idle;
                        })
                        .await;
                        ledger.reset();
                    }
                    Some(CommandMsg::LoadModel { reply, .. }) => {
                        let _ = reply.send(Err(tonic::Status::failed_precondition(
                            "engine is quarantined; load refused (fail closed)",
                        )));
                    }
                    Some(CommandMsg::UnloadModel { reply, .. }) => {
                        let _ = reply.send(Err(tonic::Status::failed_precondition(
                            "engine is quarantined; unload refused (fail closed)",
                        )));
                    }
                    Some(CommandMsg::Shutdown) | None => {
                        self.set(|s| s.phase = SupervisorPhase::Stopped).await;
                        return;
                    }
                }
                continue;
            }

            match self.boot_once(&mut cmd_rx).await {
                BootOutcome::Stopped => return,
                BootOutcome::FatalSetup { code } => {
                    // Non-crash condition (missing binary): surface and hold.
                    self.set(|s| {
                        s.phase = SupervisorPhase::Quarantined;
                        s.last_error_code = Some(code);
                        s.quarantine_reason = Some(format!("{code}: engine cannot be launched"));
                    })
                    .await;
                }
                BootOutcome::Crashed {
                    kind,
                    exit_code,
                    message,
                } => {
                    let code = kind.code();
                    // Audited before any status write: `AuditSink` guarantees
                    // the event is recorded before the state that makes it
                    // observable, so an observer of the crash/quarantine state
                    // always sees the code below.
                    self.inner.sink.audit(code, &message);
                    let quarantined = ledger.register_crash(Instant::now());
                    self.set(|s| {
                        s.last_crash = Some(LastCrash {
                            kind,
                            exit_code,
                            unix_ms: now_unix_ms(),
                        });
                        s.last_error_code = Some(code);
                        s.phase = SupervisorPhase::Idle;
                        s.pid = None;
                        s.port = None;
                        // The engine process is gone, so whatever it held in
                        // VRAM is gone with it; a stale holder must never be
                        // reported (fail closed).
                        s.loaded_model = None;
                    })
                    .await;
                    if quarantined {
                        let count = ledger.count_in_window(Instant::now());
                        self.inner.sink.audit(
                            code,
                            &format!("engine quarantined after {count} failures within budget"),
                        );
                        self.set(|s| {
                            s.phase = SupervisorPhase::Quarantined;
                            s.quarantine_reason =
                                Some(format!("{code}: {count} failures in restart window"));
                        })
                        .await;
                        continue;
                    }
                    self.set(|s| s.restart_count += 1).await;
                    let delay = backoff(
                        self.inner.config.backoff_initial,
                        ledger.count_in_window(Instant::now()).saturating_sub(1),
                        self.inner.config.backoff_max,
                    );
                    tokio::select! {
                        _ = tokio::time::sleep(delay) => {}
                        cmd = cmd_rx.recv() => {
                            match cmd {
                                Some(CommandMsg::Shutdown) | None => {
                                    self.set(|s| s.phase = SupervisorPhase::Stopped).await;
                                    return;
                                }
                                Some(CommandMsg::LoadModel { reply, .. }) => {
                                    let _ = reply.send(Err(tonic::Status::failed_precondition(
                                        "engine is restarting; load refused (fail closed)",
                                    )));
                                }
                                Some(CommandMsg::UnloadModel { reply, .. }) => {
                                    let _ = reply.send(Err(tonic::Status::failed_precondition(
                                        "engine is restarting; unload refused (fail closed)",
                                    )));
                                }
                                // Reset while waiting: fall through to a boot now.
                                _ => {}
                            }
                        }
                    }
                }
            }
        }
    }

    async fn boot_once(&self, cmd_rx: &mut mpsc::UnboundedReceiver<CommandMsg>) -> BootOutcome {
        self.set(|s| {
            s.phase = SupervisorPhase::Booting;
            s.last_error_code = None;
        })
        .await;

        if !self.inner.config.binary_path.exists() {
            self.inner.sink.audit(
                codes::OKK_ENG_BINARY_MISSING,
                &format!(
                    "engine binary {} not found; spawn not attempted",
                    self.inner.config.binary_path.display()
                ),
            );
            return BootOutcome::FatalSetup {
                code: codes::OKK_ENG_BINARY_MISSING,
            };
        }

        let token = instance_token();
        let mut cmd = Command::new(&self.inner.config.binary_path);
        for (k, v) in &self.inner.config.extra_env {
            cmd.env(k, v);
        }
        cmd.stdin(std::process::Stdio::piped())
            .stdout(std::process::Stdio::piped())
            .stderr(std::process::Stdio::piped());
        let mut child = match cmd.spawn() {
            Ok(c) => c,
            Err(e) => {
                return BootOutcome::Crashed {
                    kind: CrashKind::StartFailed,
                    exit_code: None,
                    message: format!("{C_START}: cannot spawn engine: {e}"),
                };
            }
        };

        let pid = child.id();
        let stderr_tail = self.inner.stderr_tail.clone();
        if let Some(stderr) = child.stderr.take() {
            tokio::spawn(async move {
                let mut reader = BufReader::new(stderr);
                let mut line = String::new();
                while reader.read_line(&mut line).await.unwrap_or(0) > 0 {
                    let trimmed = line.trim_end().to_string();
                    if !trimmed.is_empty() {
                        let mut tail = stderr_tail.lock().await;
                        tail.push(trimmed);
                        let keep = tail.len().saturating_sub(20);
                        if keep > 0 {
                            tail.drain(..keep);
                        }
                        drop(tail);
                    }
                    line.clear();
                }
            });
        }

        let mut stdin = match child.stdin.take() {
            Some(s) => s,
            None => {
                let _ = child.kill().await;
                return BootOutcome::Crashed {
                    kind: CrashKind::StartFailed,
                    exit_code: None,
                    message: format!("{C_START}: engine stdin unavailable"),
                };
            }
        };

        let boot = write_stdin_bootstrap(&mut stdin, &token, &self.inner.config.matrix_path);
        boot.await.ok();

        let mut stdout = BufReader::new(child.stdout.take().expect("stdout piped"));
        let mut port = None;
        let boot_failure;
        let mut line = String::new();
        loop {
            line.clear();
            match tokio::time::timeout(self.inner.config.boot_timeout, stdout.read_line(&mut line))
                .await
            {
                Ok(Ok(0)) => {
                    let status = child.wait().await.ok();
                    boot_failure = Some(format!(
                        "{C_START}: engine exited before binding ({status:?})"
                    ));
                    break;
                }
                Ok(Ok(_)) => {
                    if let Some(rest) = line.trim_end().strip_prefix("OKAKI_BOUND_PORT=") {
                        match rest.trim().parse::<u16>() {
                            Ok(p) => {
                                port = Some(p);
                                boot_failure = None;
                                break;
                            }
                            Err(_) => {
                                boot_failure =
                                    Some(format!("{C_START}: invalid bound port line {line:?}"));
                                break;
                            }
                        }
                    }
                }
                Ok(Err(e)) => {
                    boot_failure = Some(format!("{C_START}: stdout read failed: {e}"));
                    break;
                }
                Err(_) => {
                    let _ = child.kill().await;
                    let _ = child.wait().await;
                    boot_failure = Some(format!(
                        "{C_START}: bound-port timeout after {:?}",
                        self.inner.config.boot_timeout
                    ));
                    break;
                }
            }
        }

        let port = match (port, boot_failure) {
            (Some(p), None) => p,
            (None, None) => {
                return BootOutcome::Crashed {
                    kind: CrashKind::StartFailed,
                    exit_code: None,
                    message: format!("{C_START}: engine protocol violation (no port line)"),
                };
            }
            (_, Some(msg)) => {
                let exit_code = child.wait().await.ok().and_then(|s| s.code());
                return BootOutcome::Crashed {
                    kind: CrashKind::StartFailed,
                    exit_code,
                    message: msg,
                };
            }
        };

        let started_at = now_unix_ms();
        lease::write_lease(
            &self.inner.config.lease_path,
            &LeaseRecord {
                pid: pid.unwrap_or(0),
                started_at_unix_ms: started_at,
                version: env!("CARGO_PKG_VERSION").to_string(),
            },
        )
        .ok();

        self.set(|s| {
            s.pid = pid;
            s.port = Some(port);
        })
        .await;

        // Connect with the instance-token interceptor and complete the
        // protocol handshake before declaring the engine RUNNING.
        let channel = match connect(port).await {
            Ok(c) => c,
            Err(e) => {
                stop_engine(
                    &mut stdin,
                    &mut child,
                    self.inner.config.graceful_stop_timeout,
                )
                .await;
                return BootOutcome::Crashed {
                    kind: CrashKind::HandshakeRejected,
                    exit_code: child.wait().await.ok().and_then(|s| s.code()),
                    message: format!("{C_START}: cannot reach engine gRPC boundary: {e}"),
                };
            }
        };

        let ic = token_interceptor(token.clone());
        let mut lifecycle = LifecycleClient::with_interceptor(channel.clone(), ic.clone());
        let mut diagnostics = DiagnosticsClient::with_interceptor(channel, ic);
        let handshake = lifecycle
            .handshake(pb::HandshakeRequest {
                proto_major: 1,
                proto_minor: 0,
                capability_bitmap: 1,
                build_version: env!("CARGO_PKG_VERSION").to_string(),
            })
            .await;
        let rejected = match handshake {
            Ok(r) => {
                let resp = r.into_inner();
                if resp.accepted {
                    None
                } else {
                    Some(format!(
                        "engine rejected handshake: {}",
                        resp.rejection_reason
                    ))
                }
            }
            Err(status) => Some(format!("handshake RPC failed: {status}")),
        };
        if let Some(reason) = rejected {
            stop_engine(
                &mut stdin,
                &mut child,
                self.inner.config.graceful_stop_timeout,
            )
            .await;
            return BootOutcome::Crashed {
                kind: CrashKind::HandshakeRejected,
                exit_code: None,
                message: format!("{C_START}: {reason}"),
            };
        }

        self.set(|s| {
            s.phase = SupervisorPhase::Running;
            s.last_error_code = None;
        })
        .await;

        let mut ticker = tokio::time::interval(self.inner.config.heartbeat_interval);
        let mut first_fail: Option<Instant> = None;

        loop {
            tokio::select! {
                cmd = cmd_rx.recv() => {
                    match cmd {
                        Some(CommandMsg::Shutdown) | None => {
                            self.set(|s| s.phase = SupervisorPhase::Stopping).await;
                            stop_engine(&mut stdin, &mut child, self.inner.config.graceful_stop_timeout)
                                .await;
                            lease::clear_lease(&self.inner.config.lease_path);
                            self.set(|s| s.phase = SupervisorPhase::Stopped).await;
                            return BootOutcome::Stopped;
                        }
                        Some(CommandMsg::LoadModel { request, reply }) => {
                            let registry_id = request.model_registry_id.clone();
                            let call = tokio::time::timeout(
                                self.inner.config.model_call_timeout,
                                lifecycle.load(request),
                            )
                            .await;
                            let outcome = match call {
                                Ok(Ok(resp)) => Ok(resp.into_inner().model_revision),
                                Ok(Err(status)) => Err(status),
                                Err(_) => Err(tonic::Status::deadline_exceeded(
                                    "engine did not answer the load call in time",
                                )),
                            };
                            // Only a successful load makes this model the
                            // VRAM holder; a failed load leaves the prior
                            // holder untouched.
                            if outcome.is_ok() {
                                self.set(|s| s.loaded_model = Some(registry_id))
                                    .await;
                            }
                            let _ = reply.send(outcome);
                        }
                        Some(CommandMsg::UnloadModel { plan_id, reply }) => {
                            let call = tokio::time::timeout(
                                self.inner.config.model_call_timeout,
                                lifecycle.unload(pb::UnloadRequest { plan_id }),
                            )
                            .await;
                            let outcome = match call {
                                Ok(Ok(_)) => Ok(()),
                                Ok(Err(status)) => Err(status),
                                Err(_) => Err(tonic::Status::deadline_exceeded(
                                    "engine did not answer the unload call in time",
                                )),
                            };
                            if outcome.is_ok() {
                                self.set(|s| s.loaded_model = None).await;
                            }
                            let _ = reply.send(outcome);
                        }
                        // Reset while running is a no-op.
                        Some(CommandMsg::Reset) => {}
                    }
                }
                wait = child.wait() => {
                    lease::clear_lease(&self.inner.config.lease_path);
                    let status = wait.ok();
                    let exit_code = status.and_then(|s| s.code());
                    return BootOutcome::Crashed {
                        kind: CrashKind::Crash,
                        exit_code,
                        message: format!(
                            "engine exited unexpectedly ({}), supervisor restart policy applied",
                            exit_code.map_or_else(|| "no code".into(), |c| c.to_string())
                        ),
                    };
                }
                _ = ticker.tick() => {
                    let call = tokio::time::timeout(
                        self.inner.config.health_call_timeout,
                        diagnostics.snapshot(pb::SnapshotRequest {}),
                    )
                    .await;
                    match call {
                        Ok(Ok(r)) => {
                            first_fail = None;
                            let fetched = now_unix_ms();
                            let cached = CachedSnapshot::from_engine(r.into_inner(), fetched);
                            self.set(|s| s.snapshot = Some(cached)).await;
                        }
                        _ => {
                            let now = Instant::now();
                            if first_fail.is_none() {
                                first_fail = Some(now);
                            }
                            if now.duration_since(first_fail.expect("checked"))
                                >= self.inner.config.miss_deadline
                            {
                                lease::clear_lease(&self.inner.config.lease_path);
                                let _ = child.kill().await;
                                let exit_code = child.wait().await.ok().and_then(|s| s.code());
                                return BootOutcome::Crashed {
                                    kind: CrashKind::Hang,
                                    exit_code,
                                    message: "engine missed its heartbeat deadline; killed and restarting".into(),
                                };
                            }
                        }
                    }
                }
            }
        }
    }
}

enum BootOutcome {
    Stopped,
    /// Unrecoverable setup failure (no spawn attempted).
    FatalSetup {
        code: &'static str,
    },
    Crashed {
        kind: CrashKind,
        exit_code: Option<i32>,
        message: String,
    },
}

/// Graceful stop path: SHUTDOWN line, then wait, then kill (PR-021).
async fn stop_engine(stdin: &mut tokio::process::ChildStdin, child: &mut Child, timeout: Duration) {
    if stdin.write_all(b"SHUTDOWN\n").await.is_ok() {
        let _ = stdin.flush().await;
    }
    match tokio::time::timeout(timeout, child.wait()).await {
        Ok(_) => {}
        Err(_) => {
            let _ = child.kill().await;
            let _ = child.wait().await;
        }
    }
}

async fn write_stdin_bootstrap(
    stdin: &mut tokio::process::ChildStdin,
    token: &str,
    matrix_path: &std::path::Path,
) -> std::io::Result<()> {
    stdin
        .write_all(format!("TOKEN={token}\nMATRIX_PATH={}\n", matrix_path.display()).as_bytes())
        .await?;
    stdin.flush().await
}

async fn connect(port: u16) -> Result<Channel, tonic::transport::Error> {
    Endpoint::new(format!("http://127.0.0.1:{port}"))?
        .connect()
        .await
}

/// Adds the per-instance token metadata header to every RPC.
// tonic's Status size is an upstream API property.
#[allow(clippy::result_large_err)]
fn token_interceptor(
    token: String,
) -> impl Fn(tonic::Request<()>) -> Result<tonic::Request<()>, tonic::Status> + Clone {
    move |mut req: Request<()>| {
        let md = MetadataValue::try_from(token.as_str())
            .map_err(|_| tonic::Status::internal("invalid instance token"))?;
        req.metadata_mut().insert(INSTANCE_TOKEN_HEADER, md);
        Ok(req)
    }
}

static TOKEN_SEQ: AtomicU64 = AtomicU64::new(0);

/// Per-instance shared secret (bootstrap contract). Not a cryptographic
/// secret: it authenticates the supervisor-owned channel on loopback.
fn instance_token() -> String {
    use std::collections::hash_map::DefaultHasher;
    use std::hash::{Hash, Hasher};
    let mut hasher = DefaultHasher::new();
    (
        std::process::id(),
        now_unix_ms(),
        TOKEN_SEQ.fetch_add(1, Ordering::Relaxed),
    )
        .hash(&mut hasher);
    format!("{:016x}", hasher.finish())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn crash_kind_reports_the_registry_code() {
        assert_eq!(
            CrashKind::StartFailed.code(),
            okaki_errors::codes::OKK_ENG_START_FAILED
        );
        assert_eq!(
            CrashKind::HandshakeRejected.code(),
            okaki_errors::codes::OKK_ENG_START_FAILED
        );
        assert_eq!(CrashKind::Hang.code(), okaki_errors::codes::OKK_ENG_HANG);
        assert_eq!(CrashKind::Crash.code(), okaki_errors::codes::OKK_ENG_CRASH);
    }

    #[test]
    fn snapshot_freshness_is_age_against_the_fetch_stamp() {
        let mut status = EngineStatus::default();
        assert_eq!(status.snapshot_age_ms(10_000), None);
        assert!(!status.snapshot_fresh(10_000, 2_000));

        status.snapshot = Some(CachedSnapshot {
            health_state: 0,
            compat_decision: String::new(),
            active_routes: Vec::new(),
            snapshot_unix_ms: 0,
            gpu_temperature_c: 0,
            gpu_power_milliwatts: 0,
            vram_free_bytes: 0,
            last_heartbeat_unix_ms: 0,
            fetched_unix_ms: 9_000,
        });
        assert_eq!(status.snapshot_age_ms(10_000), Some(1_000));
        assert!(status.snapshot_fresh(10_000, 2_000));
        assert!(!status.snapshot_fresh(11_001, 2_000));
        // Clock skew: a fetch stamp ahead of `now` saturates to zero age
        // rather than underflowing.
        assert_eq!(status.snapshot_age_ms(8_000), Some(0));
    }
}
