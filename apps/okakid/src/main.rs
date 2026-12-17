use axum::routing::post;
use axum::{
    extract::{Path, Request, State},
    http::{HeaderValue, StatusCode},
    middleware::{self, Next},
    response::Response,
    routing::{get, Router},
    Json,
};
use errors::{codes, ErrorCode, OkakiError};
use fs2::FileExt;
use okaki_admission_planner::{evaluate_plan, AdmissionPlan, AdvisoryWarning, DryRunRequest};
use okaki_config::{load_default, validate_bind, RootConfig};
use okaki_proto::engine::v1::EngineState;
use okaki_supervisor::{
    now_unix_ms, AuditSink, EngineStatus, Supervisor, SupervisorConfig, SupervisorPhase,
};
use plan_history::{PlanHistoryStore, PlanSummary};
use rusqlite::{params, Connection};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::{
    fs::{self, OpenOptions},
    net::SocketAddr,
    path::PathBuf,
    sync::{Arc, Mutex},
    time::{Duration, SystemTime, UNIX_EPOCH},
};
use tokio::net::TcpListener;
use uuid::Uuid;

mod plan_history;

#[derive(Clone, Debug, Serialize, Deserialize, Default)]
struct ServiceStatus {
    ready: bool,
    engine_state: String,
    worker: String,
    certification: String,
    // Selected implementation route per operation class (diag-routes,
    // RT-OP-006), cached from engine snapshots; never per-token data.
    routes: Vec<String>,
    // Snapshot time (unix ms) the cached engine view came from (design §4.4:
    // cached answers carry an explicit staleness timestamp). 0 = no snapshot.
    engine_snapshot_unix_ms: u64,
}

#[derive(Clone)]
struct AppState {
    _config: RootConfig,
    status: Arc<Mutex<ServiceStatus>>,
    audit: Arc<Mutex<AuditStore>>,
    supervisor: Supervisor,
}

/// Bridges supervisor lifecycle audit events into the daemon's audit store.
struct DaemonAuditSink {
    store: Arc<Mutex<AuditStore>>,
}

impl AuditSink for DaemonAuditSink {
    fn audit(&self, code: &str, message: &str) {
        let _ = self.store.lock().unwrap().record(
            "system",
            &format!("engine.{code}"),
            "engine",
            "recorded",
            None,
            Some(message),
        );
    }
}

struct AuditStore {
    connection: Connection,
}

impl AuditStore {
    fn open(path: &PathBuf) -> Result<Self, OkakiError> {
        let connection = Connection::open(path).map_err(|e| {
            OkakiError::new(
                ErrorCode(codes::OKK_CPV_0001),
                format!("failed to open audit database at {}: {e}", path.display()),
            )
        })?;

        connection
            .execute_batch(
                r#"
            CREATE TABLE IF NOT EXISTS audit (
                seq INTEGER PRIMARY KEY AUTOINCREMENT,
                ts TEXT NOT NULL,
                actor TEXT NOT NULL,
                operation TEXT NOT NULL,
                target TEXT NOT NULL,
                result TEXT NOT NULL,
                correlation_id TEXT,
                payload_digest TEXT,
                prev_hash TEXT,
                entry_hash TEXT NOT NULL
            );
            "#,
            )
            .map_err(|e| {
                OkakiError::new(
                    ErrorCode(codes::OKK_CPV_0001),
                    format!("failed to create audit schema: {e}"),
                )
            })?;

        Ok(Self { connection })
    }

    fn record(
        &self,
        actor: &str,
        operation: &str,
        target: &str,
        result: &str,
        correlation_id: Option<&str>,
        payload_digest: Option<&str>,
    ) -> Result<(), OkakiError> {
        let ts = timestamp_utc();
        let prev_hash = self
            .connection
            .query_row(
                "SELECT entry_hash FROM audit ORDER BY seq DESC LIMIT 1",
                [],
                |row| row.get::<_, String>(0),
            )
            .unwrap_or_default();

        let seq = self
            .connection
            .query_row("SELECT COALESCE(MAX(seq), 0) + 1 FROM audit", [], |row| {
                row.get::<_, i64>(0)
            })
            .map_err(|e| {
                OkakiError::new(
                    ErrorCode(codes::OKK_CPV_0001),
                    format!("failed to read audit sequence: {e}"),
                )
            })?;

        let payload = serde_json::json!({
            "seq": seq,
            "ts": ts,
            "actor": actor,
            "operation": operation,
            "target": target,
            "result": result,
            "correlation_id": correlation_id,
            "payload_digest": payload_digest,
            "prev_hash": prev_hash,
        });
        let payload_text = payload.to_string();
        let mut hasher = Sha256::new();
        hasher.update(payload_text.as_bytes());
        let entry_hash = format!("{:x}", hasher.finalize());

        self.connection.execute(
            "INSERT INTO audit (seq, ts, actor, operation, target, result, correlation_id, payload_digest, prev_hash, entry_hash) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10)",
            params![
                seq,
                ts,
                actor,
                operation,
                target,
                result,
                correlation_id,
                payload_digest,
                prev_hash,
                entry_hash
            ],
        ).map_err(|e| OkakiError::new(ErrorCode(codes::OKK_CPV_0001), format!("failed to append audit record: {e}")))?;

        Ok(())
    }
}

#[derive(Serialize)]
struct HealthResponse {
    status: &'static str,
    ready: bool,
    engine_state: String,
    worker: String,
    certification: String,
    routes: Vec<String>,
    // Unix ms of the cached engine snapshot these values came from; 0 when no
    // engine snapshot exists. Cached (stale) views must stay timestamped.
    engine_snapshot_unix_ms: u64,
}

#[derive(Serialize)]
struct ReadyResponse {
    ready: bool,
    engine_state: String,
    worker: String,
    certification: String,
}

#[derive(Serialize)]
struct VersionResponse {
    version: &'static str,
    product: &'static str,
    certification: &'static str,
}

struct StartupLock {
    _file: fs::File,
}

impl StartupLock {
    fn acquire(name: &str) -> Result<Self, OkakiError> {
        let dir = default_state_dir();
        fs::create_dir_all(&dir).map_err(|e| {
            OkakiError::new(
                ErrorCode(codes::OKK_CPV_0001),
                format!("failed to create runtime state dir {}: {e}", dir.display()),
            )
        })?;

        let lock_path = dir.join(format!("{name}.lock"));
        let file = OpenOptions::new()
            .read(true)
            .write(true)
            .create(true)
            .truncate(true)
            .open(&lock_path)
            .map_err(|e| {
                OkakiError::new(
                    ErrorCode(codes::OKK_CPV_0001),
                    format!("failed to open lock file {}: {e}", lock_path.display()),
                )
            })?;

        match file.try_lock_exclusive() {
            Ok(()) => Ok(Self { _file: file }),
            Err(_) => Err(OkakiError::new(
                ErrorCode(codes::OKK_SVC_0102),
                format!(
                    "another okakid instance is already running ({})",
                    lock_path.display()
                ),
            )),
        }
    }
}

async fn correlation_id_middleware(
    mut request: Request,
    next: Next,
) -> Result<Response, StatusCode> {
    let maybe_id = request
        .headers()
        .get("X-Okaki-Correlation-Id")
        .and_then(|v| v.to_str().ok())
        .map(str::to_string);

    let correlation_id = maybe_id.unwrap_or_else(|| Uuid::new_v4().to_string());
    request.extensions_mut().insert(correlation_id.clone());

    let mut response = next.run(request).await;
    response.headers_mut().insert(
        "X-Okaki-Correlation-Id",
        HeaderValue::from_str(&correlation_id)
            .unwrap_or_else(|_| HeaderValue::from_static("unknown")),
    );
    response.headers_mut().insert(
        "X-Okaki-Certification",
        HeaderValue::from_static("experimental"),
    );

    Ok(response)
}

async fn healthz(State(state): State<AppState>) -> Json<HealthResponse> {
    let status = state.status.lock().unwrap().clone();
    Json(HealthResponse {
        status: "ok",
        ready: status.ready,
        engine_state: status.engine_state,
        worker: status.worker,
        certification: status.certification,
        routes: status.routes,
        engine_snapshot_unix_ms: status.engine_snapshot_unix_ms,
    })
}

async fn readyz(State(state): State<AppState>) -> Json<ReadyResponse> {
    let status = state.status.lock().unwrap().clone();
    Json(ReadyResponse {
        ready: status.ready,
        engine_state: status.engine_state,
        worker: status.worker,
        certification: status.certification,
    })
}

async fn version(State(_state): State<AppState>) -> Json<VersionResponse> {
    Json(VersionResponse {
        version: env!("CARGO_PKG_VERSION"),
        product: "okaki",
        certification: "experimental",
    })
}

async fn admin_health(State(state): State<AppState>) -> Json<HealthResponse> {
    healthz(State(state)).await
}

/// Snapshot age the control plane still trusts for readiness. The supervisor
/// polls at 1 s, so three misses make a snapshot stale (PR-020: answers come
/// from the cached snapshot only, never a fresh probe).
const READY_SNAPSHOT_MAX_AGE_MS: u64 = 3_000;

/// Maps supervisor phase + cached engine state onto the service vocabulary
/// (healthy / degraded / not_ready / compat_fail_closed).
fn engine_state_from_supervisor(st: &EngineStatus) -> &'static str {
    if st.phase != SupervisorPhase::Running {
        return "not_ready";
    }
    match st
        .snapshot
        .as_ref()
        .and_then(|s| EngineState::try_from(s.health_state).ok())
    {
        Some(EngineState::Ready) => "healthy",
        Some(EngineState::Degraded) => "degraded",
        Some(EngineState::CompatFailClosed) => "compat_fail_closed",
        _ => "not_ready",
    }
}

#[derive(Serialize)]
struct CrashView {
    kind: String,
    exit_code: Option<i32>,
    unix_ms: u64,
}

#[derive(Serialize)]
struct EngineView {
    phase: String,
    pid: Option<u32>,
    port: Option<u16>,
    restart_count: u32,
    ready: bool,
    last_crash: Option<CrashView>,
    quarantine_reason: Option<String>,
    last_error_code: Option<&'static str>,
}

#[derive(Serialize)]
struct AdminStatusResponse {
    version: &'static str,
    certification: &'static str,
    ready: bool,
    engine: EngineView,
}

#[derive(Serialize)]
struct ApiError {
    code: &'static str,
    message: String,
}

#[derive(Deserialize)]
struct ResetRequest {
    #[serde(default)]
    confirm: bool,
}

async fn admin_status(State(state): State<AppState>) -> Json<AdminStatusResponse> {
    let st = state.supervisor.status().await;
    let ready = st.is_ready(now_unix_ms(), READY_SNAPSHOT_MAX_AGE_MS);
    let engine = EngineView {
        phase: format!("{:?}", st.phase).to_ascii_lowercase(),
        pid: st.pid,
        port: st.port,
        restart_count: st.restart_count,
        ready,
        last_crash: st.last_crash.map(|c| CrashView {
            kind: format!("{:?}", c.kind).to_ascii_lowercase(),
            exit_code: c.exit_code,
            unix_ms: c.unix_ms,
        }),
        quarantine_reason: st.quarantine_reason.clone(),
        last_error_code: st.last_error_code,
    };
    Json(AdminStatusResponse {
        version: env!("CARGO_PKG_VERSION"),
        certification: "experimental",
        ready,
        engine,
    })
}

async fn admin_engine_reset(
    State(state): State<AppState>,
    body: Option<Json<ResetRequest>>,
) -> Result<Json<serde_json::Value>, (StatusCode, Json<ApiError>)> {
    if !body.is_some_and(|b| b.0.confirm) {
        let _ = state.audit.lock().unwrap().record(
            "operator",
            "admin.engine.reset",
            "engine",
            "rejected",
            None,
            Some("confirm=true required (OKK-ADM-0001)"),
        );
        return Err((
            StatusCode::BAD_REQUEST,
            Json(ApiError {
                code: codes::OKK_ADM_0001,
                message: "engine reset requires confirm=true in the JSON body".to_string(),
            }),
        ));
    }
    state.supervisor.reset().await;
    let _ = state.audit.lock().unwrap().record(
        "operator",
        "admin.engine.reset",
        "engine",
        "ok",
        None,
        Some("restart budget and quarantine cleared"),
    );
    Ok(Json(serde_json::json!({ "status": "reset_requested" })))
}

/// Dry-run admission planning (PR-031, RT-ADM-001..003) with plan-history
/// persistence (PR-032, RT-ADM-008, PM-03). Still free of admission,
/// registry, audit, and engine interaction: the only durable effect is the
/// plan-history record that makes the plan and its structured advisories
/// auditable. Every planner failure mode — malformed JSON, missing or
/// unknown fields, out-of-range literals, planner rejections — is reported
/// as the registry-coded OKK-ADM-0002 with HTTP 422 (RT-ADMGT-004) and
/// changes nothing, so the body is parsed manually instead of via the `Json`
/// extractor (whose rejection would lose the error code). A plan that cannot
/// be persisted is withheld fail-closed as OKK-ADM-0003 instead of being
/// returned without its audit trail.
async fn admin_admission_dry_run(
    State(store): State<Arc<Mutex<PlanHistoryStore>>>,
    body: axum::body::Bytes,
) -> Result<Json<AdmissionPlan>, (StatusCode, Json<ApiError>)> {
    let rejected = |message: String| {
        (
            StatusCode::UNPROCESSABLE_ENTITY,
            Json(ApiError {
                code: codes::OKK_ADM_0002,
                message,
            }),
        )
    };
    let req: DryRunRequest = serde_json::from_slice(&body)
        .map_err(|err| rejected(format!("invalid request body: {err}")))?;
    let plan = evaluate_plan(&req).map_err(|err| rejected(err.to_string()))?;
    let plan_json = serde_json::to_string(&plan).map_err(|err| {
        plan_history::http_error(&OkakiError::new(
            ErrorCode(codes::OKK_ADM_0003),
            format!("failed to serialize admission plan: {err}"),
        ))
    })?;
    store
        .lock()
        .unwrap()
        .record_plan(&plan, &req.model_id, &plan_json)
        .map_err(|err| plan_history::http_error(&err))?;
    Ok(Json(plan))
}

/// Recorded dry-run plans, newest first (PR-032).
async fn admin_admission_plans(
    State(store): State<Arc<Mutex<PlanHistoryStore>>>,
) -> Result<Json<Vec<PlanSummary>>, (StatusCode, Json<ApiError>)> {
    store
        .lock()
        .unwrap()
        .list_plans()
        .map(Json)
        .map_err(|err| plan_history::http_error(&err))
}

/// One recorded plan with its structured advisories, keyed by plan id
/// (PR-032).
async fn admin_admission_plan_detail(
    State(store): State<Arc<Mutex<PlanHistoryStore>>>,
    Path(plan_id): Path<String>,
) -> Result<Json<PlanDetailResponse>, (StatusCode, Json<ApiError>)> {
    let record = store
        .lock()
        .unwrap()
        .get_plan(&plan_id)
        .map_err(|err| plan_history::http_error(&err))?;
    let Some(record) = record else {
        return Err((
            StatusCode::NOT_FOUND,
            Json(ApiError {
                code: codes::OKK_ADM_0004,
                message: format!("no admission plan with plan_id {plan_id} in the plan history"),
            }),
        ));
    };
    // Re-typed rather than `serde_json::Value`: a generic Value map would
    // re-sort object keys, so the nested advisories would lose the canonical
    // field order the typed `advisories` array preserves (PM-03).
    let plan_payload: AdmissionPlan = serde_json::from_str(&record.plan_json).map_err(|err| {
        plan_history::http_error(&OkakiError::new(
            ErrorCode(codes::OKK_ADM_0003),
            format!("persisted plan JSON is unreadable: {err}"),
        ))
    })?;
    Ok(Json(PlanDetailResponse {
        plan_id: record.plan_id,
        created_at: record.created_at,
        model_id: record.model_id,
        model_revision: record.model_revision,
        execution_class: record.execution_class,
        backend: record.backend,
        limiting_resource: record.limiting_resource,
        plan_digest: record.plan_digest,
        advisories: record.advisories,
        plan: plan_payload,
    }))
}

/// One recorded plan with its structured advisories (PR-032). The
/// `advisories` array is serialized from the typed `AdvisoryWarning`
/// fields — declaration order, compact — so the bytes are exactly the
/// canonical renderer output `okakictl` prints for the same record (PM-03).
/// A `serde_json::Value` intermediary would re-sort keys and break that
/// byte-identity, hence the typed response struct.
#[derive(Serialize)]
struct PlanDetailResponse {
    plan_id: String,
    created_at: String,
    model_id: String,
    model_revision: String,
    execution_class: String,
    backend: String,
    limiting_resource: Option<String>,
    plan_digest: String,
    advisories: Vec<AdvisoryWarning>,
    plan: AdmissionPlan,
}

/// Admission routes carry only the plan-history store: no supervisor,
/// registry, or audit handle, so the surface cannot touch admission or
/// engine state (design §6.2).
fn admission_router(store: Arc<Mutex<PlanHistoryStore>>) -> Router {
    Router::new()
        .route("/dry-run", post(admin_admission_dry_run))
        .route("/plans", get(admin_admission_plans))
        .route("/plans/{plan_id}", get(admin_admission_plan_detail))
        .with_state(store)
}

fn app_router(state: AppState, plan_history: Arc<Mutex<PlanHistoryStore>>) -> Router {
    Router::new()
        .route("/healthz", get(healthz))
        .route("/readyz", get(readyz))
        .route("/admin/v1/version", get(version))
        .route("/admin/v1/health", get(admin_health))
        .route("/admin/v1/status", get(admin_status))
        .route("/admin/v1/engine/reset", post(admin_engine_reset))
        .with_state(state)
        .nest("/admin/v1/admission", admission_router(plan_history))
        .layer(middleware::from_fn(correlation_id_middleware))
}

fn default_state_dir() -> PathBuf {
    let home = std::env::var("HOME")
        .or_else(|_| std::env::var("USERPROFILE"))
        .unwrap_or_else(|_| ".".to_string());

    if cfg!(windows) {
        PathBuf::from(home)
            .join("AppData")
            .join("Local")
            .join("Okaki")
    } else {
        PathBuf::from(home)
            .join(".local")
            .join("state")
            .join("okaki")
    }
}

fn default_audit_path() -> PathBuf {
    default_state_dir().join("audit.db")
}

fn timestamp_utc() -> String {
    let now = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default();
    let secs = now.as_secs();
    let nanos = now.subsec_nanos();
    format!("{secs}.{nanos:09}Z")
}

#[tokio::main]
async fn main() {
    if let Err(err) = run().await {
        eprintln!("{}: {}", err.code, err.message);
        std::process::exit(1);
    }
}

async fn run() -> Result<(), OkakiError> {
    let config = load_default().map_err(|e| {
        OkakiError::new(
            ErrorCode(codes::OKK_CPV_0001),
            format!("invalid service configuration: {e}"),
        )
    })?;

    validate_bind(&config.service.bind).map_err(|e| {
        OkakiError::new(
            ErrorCode(codes::OKK_SEC_0101),
            format!("{e}. use a loopback bind such as 127.0.0.1:8443"),
        )
    })?;

    let _startup_lock = StartupLock::acquire("okaki")?;
    let audit_store = Arc::new(Mutex::new(AuditStore::open(&default_audit_path())?));
    // Admission plan history (PR-032): dry-run plans and their structured
    // advisories are persisted here; opening is fail-closed like the audit
    // store so the daemon never serves an unrecorded-plan surface.
    let plan_history = Arc::new(Mutex::new(PlanHistoryStore::open(
        &default_state_dir().join("plan-history.db"),
    )?));
    audit_store
        .lock()
        .unwrap()
        .record(
            "system",
            "startup",
            "okakid",
            "ok",
            Some("startup"),
            Some("root-config-load"),
        )
        .map_err(|e| {
            OkakiError::new(
                ErrorCode(codes::OKK_CPV_0001),
                format!("failed to initialize audit log: {e}"),
            )
        })?;

    let addr: SocketAddr = config.service.bind.parse().map_err(|e| {
        OkakiError::new(
            ErrorCode(codes::OKK_SEC_0101),
            format!("invalid bind address '{}': {e}", config.service.bind),
        )
    })?;

    let status = Arc::new(Mutex::new(ServiceStatus {
        ready: false,
        engine_state: "not_ready".to_string(),
        worker: "none".to_string(),
        certification: "experimental".to_string(),
        routes: Vec::new(),
        engine_snapshot_unix_ms: 0,
    }));

    // Engine supervisor (PR-016..022). Startup reaps an orphan engine from a
    // held lease before spawning; readiness comes from the cached snapshot.
    let mut supervisor_config = SupervisorConfig {
        binary_path: config
            .engine
            .binary_path
            .as_deref()
            .map(PathBuf::from)
            .unwrap_or_else(|| PathBuf::from("okaki-engine")),
        matrix_path: config
            .engine
            .matrix_path
            .as_deref()
            .map(PathBuf::from)
            .unwrap_or_else(|| PathBuf::from("schema/compatibility.yaml")),
        lease_path: default_state_dir().join("engine.lease"),
        ..SupervisorConfig::default()
    };
    if let Some(secs) = config.engine.restart_window_secs {
        supervisor_config.restart_window = Duration::from_secs(secs);
    }
    if let Some(budget) = config.engine.restart_budget {
        supervisor_config.restart_budget = budget;
    }
    let supervisor = Supervisor::start(
        supervisor_config,
        Arc::new(DaemonAuditSink {
            store: audit_store.clone(),
        }),
    )
    .await;

    // Bridge supervisor status into the health/ready snapshots (1 s poll).
    let poll_status = status.clone();
    let poll_supervisor = supervisor.clone();
    tokio::spawn(async move {
        loop {
            if let Some(st) = poll_supervisor.status_snapshot() {
                let mut s = poll_status.lock().unwrap();
                s.ready = st.is_ready(now_unix_ms(), READY_SNAPSHOT_MAX_AGE_MS);
                s.engine_state = engine_state_from_supervisor(&st).to_string();
                s.worker = match (st.phase, st.pid) {
                    (SupervisorPhase::Running, Some(pid)) => format!("engine:{pid}"),
                    _ => "none".to_string(),
                };
                s.routes = st
                    .snapshot
                    .as_ref()
                    .map(|snapshot| snapshot.active_routes.clone())
                    .unwrap_or_default();
                s.engine_snapshot_unix_ms = st
                    .snapshot
                    .as_ref()
                    .map_or(0, |snapshot| snapshot.snapshot_unix_ms);
            }
            tokio::time::sleep(Duration::from_millis(1000)).await;
        }
    });

    let state = AppState {
        _config: config.clone(),
        status,
        audit: audit_store,
        supervisor: supervisor.clone(),
    };

    let listener = TcpListener::bind(addr).await.map_err(|e| {
        OkakiError::new(
            ErrorCode(codes::OKK_SEC_0101),
            format!("failed to bind '{}': {e}", config.service.bind),
        )
    })?;

    println!(
        "okakid {} listening on {}",
        env!("CARGO_PKG_VERSION"),
        config.service.bind
    );

    axum::serve(
        listener,
        app_router(state, plan_history).into_make_service(),
    )
    .with_graceful_shutdown(shutdown_signal())
    .await
    .map_err(|e| {
        OkakiError::new(
            ErrorCode(codes::OKK_SRV_OVERLOADED),
            format!("http shell failed: {e}"),
        )
    })?;

    // Graceful shutdown order (PR-021): engine stops before the control
    // plane finishes tearing down.
    supervisor.stop().await;

    Ok(())
}

async fn shutdown_signal() {
    let ctrl_c = async {
        tokio::signal::ctrl_c().await.ok();
    };

    #[cfg(unix)]
    let terminate = async {
        match tokio::signal::unix::signal(tokio::signal::unix::SignalKind::terminate()) {
            Ok(mut sig) => {
                sig.recv().await;
            }
            Err(_) => std::future::pending::<()>().await,
        }
    };
    #[cfg(not(unix))]
    let terminate = std::future::pending::<()>();

    tokio::select! {
        () = ctrl_c => {}
        () = terminate => {}
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use okaki_proto::engine::v1::EngineState;
    use okaki_supervisor::{CachedSnapshot, SupervisorPhase};

    #[test]
    fn health_response_exposes_snapshot_timestamp() {
        // Cached (possibly stale) engine views must stay timestamped so
        // operators can age the routes/engine_state they are served.
        let json = serde_json::to_value(HealthResponse {
            status: "ok",
            ready: false,
            engine_state: "not_ready".to_string(),
            worker: "none".to_string(),
            certification: "experimental".to_string(),
            routes: vec!["gemm=cuda".to_string()],
            engine_snapshot_unix_ms: 1_700_000_000_000,
        })
        .expect("serialize");
        assert_eq!(json["engine_snapshot_unix_ms"], 1_700_000_000_000u64);
        assert_eq!(json["routes"][0], "gemm=cuda");
    }

    fn status(phase: SupervisorPhase, health_state: i32) -> EngineStatus {
        EngineStatus {
            phase,
            pid: Some(1234),
            port: Some(50051),
            restart_count: 0,
            last_crash: None,
            quarantine_reason: None,
            last_error_code: None,
            snapshot: Some(CachedSnapshot {
                health_state,
                compat_decision: "allow".into(),
                active_routes: Vec::new(),
                snapshot_unix_ms: 0,
                last_heartbeat_unix_ms: 0,
                fetched_unix_ms: 0,
            }),
        }
    }

    #[test]
    fn maps_ready_to_healthy() {
        assert_eq!(
            engine_state_from_supervisor(&status(
                SupervisorPhase::Running,
                EngineState::Ready as i32
            )),
            "healthy"
        );
    }

    #[test]
    fn maps_engine_states_to_service_states() {
        assert_eq!(
            engine_state_from_supervisor(&status(
                SupervisorPhase::Running,
                EngineState::Degraded as i32
            )),
            "degraded"
        );
        assert_eq!(
            engine_state_from_supervisor(&status(
                SupervisorPhase::Running,
                EngineState::CompatFailClosed as i32
            )),
            "compat_fail_closed"
        );
        assert_eq!(
            engine_state_from_supervisor(&status(
                SupervisorPhase::Running,
                EngineState::Starting as i32
            )),
            "not_ready"
        );
    }

    #[test]
    fn non_running_phases_are_not_ready() {
        for phase in [
            SupervisorPhase::Idle,
            SupervisorPhase::Booting,
            SupervisorPhase::Quarantined,
            SupervisorPhase::Stopping,
            SupervisorPhase::Stopped,
        ] {
            assert_eq!(
                engine_state_from_supervisor(&status(phase, EngineState::Ready as i32)),
                "not_ready"
            );
        }
    }

    // --- PR-031: dry-run admission endpoint -----------------------------

    use tower::ServiceExt;

    fn dry_run_body() -> serde_json::Value {
        serde_json::json!({
            "model_id": "test-model",
            "model_revision": "rev-0001",
            "runtime_profile": "EXACT",
            "slots": 2,
            "context_limit_tokens": 4096,
            "kv_format": "q8_0",
            "micro_batch": 1,
            "capability_matrix_revision": "cm-2026.01",
            "total_layers": 32,
            "per_layer_weight_bytes": 268435456u64,
            "non_layer_weight_bytes": 1073741824u64,
            "kv_bytes_per_slot_token": 65536u64,
            "hidden_size": 4096,
            "vocab_size": 32000,
            "compute_capability": "8.6",
            "driver_version": "560.94",
            "gpu_uuid": "GPU-3090-test",
            "total_memory_bytes": 25769803776u64,
            "available_host_memory_bytes": 34359738368u64,
            "external_committed_bytes": 0u64,
            "display_used_bytes": 1073741824u64
        })
    }

    // The dry-run route is deliberately stateless: no supervisor, audit, or
    // registry handle exists on its path, so it cannot mutate anything.
    fn dry_run_router() -> Router {
        admission_test_router(Arc::new(Mutex::new(PlanHistoryStore::open_in_memory())))
    }

    /// Admission router nested at its production prefix, with a fresh
    /// in-memory plan-history store, for full-URI tests (PR-032).
    fn admission_test_router(store: Arc<Mutex<PlanHistoryStore>>) -> Router {
        Router::new().nest("/admin/v1/admission", admission_router(store))
    }

    async fn get_json(router: Router, uri: &str) -> (StatusCode, serde_json::Value) {
        let response = router
            .oneshot(
                axum::http::Request::get(uri)
                    .body(axum::body::Body::empty())
                    .unwrap(),
            )
            .await
            .unwrap();
        let status = response.status();
        let bytes = axum::body::to_bytes(response.into_body(), usize::MAX)
            .await
            .unwrap();
        let payload: serde_json::Value = serde_json::from_slice(&bytes).unwrap_or_default();
        (status, payload)
    }

    async fn post_dry_run(body: serde_json::Value) -> (StatusCode, serde_json::Value) {
        let response = dry_run_router()
            .oneshot(
                axum::http::Request::post("/admin/v1/admission/dry-run")
                    .header(axum::http::header::CONTENT_TYPE, "application/json")
                    .body(axum::body::Body::from(body.to_string()))
                    .unwrap(),
            )
            .await
            .unwrap();
        let status = response.status();
        let bytes = axum::body::to_bytes(response.into_body(), 1 << 20)
            .await
            .unwrap();
        // Every dry-run response (plan or coded rejection) is JSON.
        let value = serde_json::from_slice(&bytes).unwrap();
        (status, value)
    }

    #[tokio::test]
    async fn dry_run_returns_an_a3_plan_for_valid_requests() {
        let (status, body) = post_dry_run(dry_run_body()).await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(body["execution_class"], "FULL_GPU");
        assert_eq!(body["backend"], "cuda-cublaslt");
        assert_eq!(body["slots"], 2);
        assert_eq!(body["context_limit_tokens"], 4096);
        assert!(body["limiting_resource"].is_null());
        for key in [
            "plan_id",
            "plan_digest",
            "model_revision",
            "runtime_profile",
            "execution_class",
            "backend",
            "hardware_snapshot_digest",
            "capability_matrix_revision",
            "gpu_layers",
            "cpu_layers",
            "estimated_peak_vram_bytes",
            "estimated_peak_ram_bytes",
            "kv_cache_bytes",
            "workspace_bytes",
            "slots",
            "context_limit_tokens",
            "quality_changes",
            "warnings",
            "limiting_resource",
            "created_at",
        ] {
            assert!(body.get(key).is_some(), "missing A.3 key {key}");
        }
    }

    #[tokio::test]
    async fn dry_run_is_repeatable_without_mutation() {
        // Identical requests produce identical digests: the endpoint keeps no
        // state between calls, so nothing it observed changed the inputs.
        let first = post_dry_run(dry_run_body()).await;
        let second = post_dry_run(dry_run_body()).await;
        assert_eq!(first.0, StatusCode::OK);
        assert_eq!(first.1["plan_digest"], second.1["plan_digest"]);
        assert_eq!(
            first.1["hardware_snapshot_digest"],
            second.1["hardware_snapshot_digest"]
        );
        assert_ne!(first.1["plan_id"], second.1["plan_id"]);
    }

    #[tokio::test]
    async fn dry_run_rejects_invalid_requests_fail_closed() {
        let mut body = dry_run_body();
        body["slots"] = serde_json::json!(0);
        let (status, payload) = post_dry_run(body).await;
        assert_eq!(status, StatusCode::UNPROCESSABLE_ENTITY);
        assert_eq!(payload["code"], "OKK-ADM-0002");

        // Unknown fields, missing required fields, and malformed bodies all
        // come back as the registry-coded error, never an uncoded response.
        let mut body = dry_run_body();
        body["typo_field"] = serde_json::json!(7);
        let (status, payload) = post_dry_run(body).await;
        assert_eq!(status, StatusCode::UNPROCESSABLE_ENTITY);
        assert_eq!(payload["code"], "OKK-ADM-0002");

        let mut body = dry_run_body();
        body.as_object_mut()
            .unwrap()
            .remove("kv_bytes_per_slot_token");
        let (status, payload) = post_dry_run(body).await;
        assert_eq!(status, StatusCode::UNPROCESSABLE_ENTITY);
        assert_eq!(payload["code"], "OKK-ADM-0002");

        let response = dry_run_router()
            .oneshot(
                axum::http::Request::post("/admin/v1/admission/dry-run")
                    .header(axum::http::header::CONTENT_TYPE, "application/json")
                    .body(axum::body::Body::from("{not json"))
                    .unwrap(),
            )
            .await
            .unwrap();
        assert_eq!(response.status(), StatusCode::UNPROCESSABLE_ENTITY);
        let bytes = axum::body::to_bytes(response.into_body(), 1 << 20)
            .await
            .unwrap();
        let payload: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
        assert_eq!(payload["code"], "OKK-ADM-0002");
    }

    #[tokio::test]
    async fn dry_run_rejects_out_of_range_integer_literals() {
        // canonical-json §1 rule 6: integers outside the exact range must
        // fail closed rather than be silently accepted or rounded.
        let mut body = dry_run_body();
        body["per_layer_weight_bytes"] = serde_json::json!("18446744073709551616");
        let parsed: Result<DryRunRequest, _> = serde_json::from_str(&body.to_string());
        assert!(parsed.is_err());
        let response = dry_run_router()
            .oneshot(
                axum::http::Request::post("/admin/v1/admission/dry-run")
                    .header(axum::http::header::CONTENT_TYPE, "application/json")
                    .body(axum::body::Body::from(
                        body.to_string()
                            .replace("\"18446744073709551616\"", "18446744073709551616"),
                    ))
                    .unwrap(),
            )
            .await
            .unwrap();
        assert_eq!(response.status(), StatusCode::UNPROCESSABLE_ENTITY);
        let bytes = axum::body::to_bytes(response.into_body(), 1 << 20)
            .await
            .unwrap();
        let payload: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
        assert_eq!(payload["code"], "OKK-ADM-0002");
    }

    // --- PR-032: structured advisories, plan history, canonical rendering --

    /// A request that the planner rejects NOT_RUNNABLE while emitting a
    /// reduce-slots advisory: tiny KV cache (8 MiB/token) with 64 GiB
    /// available host memory makes the KV budget the limiting resource.
    fn not_runnable_dry_run_body() -> serde_json::Value {
        let mut body = dry_run_body();
        body["available_host_memory_bytes"] = serde_json::json!(68719476736i64);
        body["kv_bytes_per_slot_token"] = serde_json::json!(8388608);
        body
    }

    #[tokio::test]
    async fn dry_run_advisories_round_trip_with_all_structured_fields() {
        // RT-ADM-008 / PM-03: the emitted advisory is persisted with all
        // five structured fields and reads back identically from the plan
        // history.
        let router =
            admission_test_router(Arc::new(Mutex::new(PlanHistoryStore::open_in_memory())));

        let response = router
            .clone()
            .oneshot(
                axum::http::Request::post("/admin/v1/admission/dry-run")
                    .header(axum::http::header::CONTENT_TYPE, "application/json")
                    .body(axum::body::Body::from(
                        not_runnable_dry_run_body().to_string(),
                    ))
                    .unwrap(),
            )
            .await
            .unwrap();
        assert_eq!(response.status(), StatusCode::OK);
        let bytes = axum::body::to_bytes(response.into_body(), 1 << 20)
            .await
            .unwrap();
        let plan: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
        let plan_id = plan["plan_id"].as_str().expect("plan_id").to_string();

        let (status, listed) = get_json(router.clone(), "/admin/v1/admission/plans").await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(listed.as_array().unwrap().len(), 1);
        assert_eq!(listed[0]["plan_id"], plan_id);
        assert_eq!(listed[0]["advisory_count"], 1);

        let (status, detail) =
            get_json(router, &format!("/admin/v1/admission/plans/{plan_id}")).await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(
            detail["advisories"].as_array().unwrap().len(),
            1,
            "one reduce-slots advisory expected"
        );
        let advisory = &detail["advisories"][0];
        assert_eq!(advisory["suggestion_kind"], "reduce_slots");
        assert_eq!(advisory["field"], "slots");
        assert_eq!(
            advisory["target_value"], "1",
            "target_value carries the structured reduction target"
        );
        assert!(advisory["expected_effect"]
            .as_str()
            .unwrap()
            .contains("KV cache shrinks"));
        assert_eq!(
            advisory["kb_id"], "",
            "planner remediation carries no KB id yet"
        );
        // The persisted plan payload must equal the returned plan, advisory
        // warnings included (design §6.2: plan history is the audit trail).
        assert_eq!(detail["plan"]["plan_id"], plan_id);
        assert_eq!(detail["plan"]["warnings"], plan["warnings"]);
    }

    #[tokio::test]
    async fn plan_detail_renders_advisories_identically_to_the_canonical_renderer() {
        // PM-03: the API's advisories payload is byte-identical to the
        // canonical renderer output that okakictl prints for the same
        // record — no prose, same key order, same compact encoding.
        let router =
            admission_test_router(Arc::new(Mutex::new(PlanHistoryStore::open_in_memory())));

        let response = router
            .clone()
            .oneshot(
                axum::http::Request::post("/admin/v1/admission/dry-run")
                    .header(axum::http::header::CONTENT_TYPE, "application/json")
                    .body(axum::body::Body::from(
                        not_runnable_dry_run_body().to_string(),
                    ))
                    .unwrap(),
            )
            .await
            .unwrap();
        assert_eq!(response.status(), StatusCode::OK);
        let bytes = axum::body::to_bytes(response.into_body(), 1 << 20)
            .await
            .unwrap();
        let plan: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
        let plan_id = plan["plan_id"].as_str().expect("plan_id").to_string();

        let (status, raw) = {
            let response = router
                .oneshot(
                    axum::http::Request::get(format!("/admin/v1/admission/plans/{plan_id}"))
                        .body(axum::body::Body::empty())
                        .unwrap(),
                )
                .await
                .unwrap();
            assert_eq!(response.status(), StatusCode::OK);
            let bytes = axum::body::to_bytes(response.into_body(), 1 << 20)
                .await
                .unwrap();
            (StatusCode::OK, String::from_utf8(bytes.to_vec()).unwrap())
        };
        assert_eq!(status, StatusCode::OK);

        // The planner's canonical renderer, applied to the advisories the
        // planner itself emits for this request, must appear verbatim in
        // the stored detail payload.
        let golden = include_str!(
            "../../../crates/admission-planner/tests/golden/advisories_canonical.json"
        );
        let canonical = okaki_admission_planner::advisories_from_json(golden).unwrap();
        assert_eq!(
            okaki_admission_planner::canonical_advisories_json(&canonical),
            golden,
            "golden fixture must equal canonical renderer output"
        );

        let advisories: Vec<AdvisoryWarning> = okaki_admission_planner::advisories_from_json(
            &serde_json::to_string(&plan["warnings"]).unwrap(),
        )
        .unwrap();
        assert_eq!(advisories.len(), 1);
        let canonical_line = okaki_admission_planner::canonical_advisories_json(&advisories);
        assert!(
            raw.contains(&canonical_line),
            "detail payload must embed the canonical advisories JSON verbatim; got: {raw}"
        );
        // The nested persisted plan (typed, not a generic Value) must keep
        // canonical advisory field order too, so `plan.warnings` and
        // `advisories` never disagree (review finding: reordered warnings).
        let warnings_at = raw
            .find("\"warnings\":[{")
            .expect("nested plan carries the warnings array");
        assert!(
            raw[warnings_at..].starts_with("\"warnings\":[{\"suggestion_kind\":"),
            "nested plan warnings must start with the canonical first field; got: {}",
            &raw[warnings_at..warnings_at + 80.min(raw.len() - warnings_at)]
        );
    }

    #[tokio::test]
    async fn plan_detail_unknown_id_fails_closed_with_registry_code() {
        let router =
            admission_test_router(Arc::new(Mutex::new(PlanHistoryStore::open_in_memory())));
        let (status, payload) = get_json(router, "/admin/v1/admission/plans/no-such-plan").await;
        assert_eq!(status, StatusCode::NOT_FOUND);
        assert_eq!(payload["code"], "OKK-ADM-0004");
    }

    #[tokio::test]
    async fn dry_run_persistence_failure_is_fail_closed() {
        // PM-03 / fail-closed: a plan that cannot be persisted must be
        // withheld with OKK-ADM-0003, not returned without its audit trail.
        let store = Arc::new(Mutex::new(PlanHistoryStore::open_in_memory()));
        {
            store
                .lock()
                .unwrap()
                .connection()
                .execute_batch("DROP TABLE advisories;")
                .expect("drop advisories table");
        }
        let router = admission_test_router(store.clone());
        let response = router
            .oneshot(
                axum::http::Request::post("/admin/v1/admission/dry-run")
                    .header(axum::http::header::CONTENT_TYPE, "application/json")
                    .body(axum::body::Body::from(
                        not_runnable_dry_run_body().to_string(),
                    ))
                    .unwrap(),
            )
            .await
            .unwrap();
        assert_eq!(response.status(), StatusCode::INTERNAL_SERVER_ERROR);
        let bytes = axum::body::to_bytes(response.into_body(), 1 << 20)
            .await
            .unwrap();
        let payload: serde_json::Value = serde_json::from_slice(&bytes).unwrap();
        assert_eq!(payload["code"], "OKK-ADM-0003");
        // The transaction rolled back: no plan row survived.
        let guard = store.lock().unwrap();
        let count: i64 = guard
            .connection()
            .query_row("SELECT COUNT(*) FROM plans", [], |row| row.get(0))
            .expect("count plans");
        assert_eq!(count, 0);
    }
}
