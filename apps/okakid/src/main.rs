use axum::body::{Body, Bytes};
use axum::routing::post;
use axum::{
    extract::{Path, Request, State},
    http::{HeaderName, HeaderValue, StatusCode},
    middleware::{self, Next},
    response::Response,
    routing::{delete, get, Router},
    Json,
};
use errors::{codes, ErrorCode, OkakiError};
use fs2::FileExt;
use okaki_admission_planner::{
    evaluate_plan, rfc3339_utc, AdmissionPlan, AdvisoryWarning, DryRunRequest,
};
use okaki_config::{load_default, validate_bind, RootConfig};
use okaki_observability::{BundleInput, EngineSnapshot, MetricsRegistry};
use okaki_precheck::{
    evaluate as evaluate_precheck, GateAcceptance, PrecheckFinding, PrecheckReport, PrecheckRequest,
};
use okaki_proto::engine::v1::EngineState;
use okaki_registration::{
    CachedSummary, ModelRegistry, ReadyManifest, RegisteredModel, RegistrationError,
};
use okaki_staging::{StagingArea, StagingEntry, StagingError};
use okaki_supervisor::{
    now_unix_ms, AuditSink, EngineStatus, ModelLocator, Supervisor, SupervisorConfig,
    SupervisorPhase,
};
use plan_history::{AppliedAdmission, PlanHistoryStore, PlanSummary};
use rusqlite::{params, Connection, OptionalExtension};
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
    metrics: Arc<MetricsRegistry>,
}

/// Admission-surface state: the plan-history store plus the audit store, so
/// admission mutations (apply, invalidation) are auditable (design §6.2,
/// PM-03). Like the admission router itself it carries no supervisor or
/// engine handle.
#[derive(Clone)]
struct AdmissionState {
    store: Arc<Mutex<PlanHistoryStore>>,
    audit: Arc<Mutex<AuditStore>>,
}

/// Model-acquisition PRECHECK surface state (PR-058, design §8): declared
/// metadata evaluation, plus the durable store of gated-model operator
/// acceptances whose audit trail is the verification source. No supervisor,
/// registry, network, or filesystem handle: PRECHECK never starts a
/// download.
#[derive(Clone)]
struct ModelSurfaceState {
    models: Arc<Mutex<ModelStore>>,
    audit: Arc<Mutex<AuditStore>>,
}

/// Staging-maintenance state (PR-059, RT-MOD-009): the content-addressed
/// staging area plus the audit store, so discovery and removal are the only
/// operations the surface offers and removal is always auditable.
#[derive(Clone)]
struct StagingState {
    area: Arc<Mutex<StagingArea>>,
    audit: Arc<Mutex<AuditStore>>,
}

/// Model-registry management state (PR-064, RT-ADMGT-002, design §5.2).
/// Unlike the PRECHECK and staging surfaces this one carries a supervisor
/// handle: `load`/`unload` issue engine lifecycle commands with the OD-12
/// locator (registry ID + committed file path + SHA-256) resolved from the
/// registry row — the deferred part of DEC-20261218-02.
#[derive(Clone)]
struct ModelRegistryState {
    registry: Arc<Mutex<ModelRegistry>>,
    models_root: PathBuf,
    plans: Arc<Mutex<PlanHistoryStore>>,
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

/// Durable store for gated-model operator acceptances (PR-058, PM-01). An
/// acceptance row is written only together with its `models.accept_gate`
/// audit entry; PRECHECK consults this store so an acceptance is verified
/// against an audited record rather than trusted from the request body.
/// Like the audit store, opening is fail-closed.
struct ModelStore {
    connection: Connection,
}

impl ModelStore {
    fn open(path: &PathBuf) -> Result<Self, OkakiError> {
        let connection = Connection::open(path).map_err(|e| {
            OkakiError::new(
                ErrorCode(codes::OKK_CPV_0001),
                format!("failed to open model store at {}: {e}", path.display()),
            )
        })?;

        connection
            .execute_batch(
                r#"
            CREATE TABLE IF NOT EXISTS gate_acceptance (
                acceptance_id TEXT PRIMARY KEY,
                source_ref TEXT NOT NULL,
                accepted_by TEXT NOT NULL,
                accepted_at_unix_ms INTEGER NOT NULL
            );
            "#,
            )
            .map_err(|e| {
                OkakiError::new(
                    ErrorCode(codes::OKK_CPV_0001),
                    format!("failed to create model-store schema: {e}"),
                )
            })?;

        Ok(Self { connection })
    }

    /// Records an operator acceptance for a gated model (PR-058, PM-01).
    fn record_acceptance(&self, acceptance: &GateAcceptance) -> Result<(), OkakiError> {
        self.connection
            .execute(
                "INSERT OR REPLACE INTO gate_acceptance (acceptance_id, source_ref, accepted_by, accepted_at_unix_ms) VALUES (?1, ?2, ?3, ?4)",
                params![
                    acceptance.acceptance_id,
                    acceptance.source_ref,
                    acceptance.accepted_by,
                    acceptance.accepted_at_unix_ms as i64
                ],
            )
            .map_err(|e| {
                OkakiError::new(
                    ErrorCode(codes::OKK_CPV_0001),
                    format!("failed to persist gate acceptance: {e}"),
                )
            })?;
        Ok(())
    }

    fn get_acceptance(&self, acceptance_id: &str) -> Result<Option<GateAcceptance>, OkakiError> {
        self.connection
            .query_row(
                "SELECT acceptance_id, source_ref, accepted_by, accepted_at_unix_ms FROM gate_acceptance WHERE acceptance_id = ?1",
                params![acceptance_id],
                |row| {
                    Ok(GateAcceptance {
                        acceptance_id: row.get(0)?,
                        source_ref: row.get(1)?,
                        accepted_by: row.get(2)?,
                        accepted_at_unix_ms: row.get::<_, i64>(3)?
                            .try_into()
                            .unwrap_or(u64::MAX),
                    })
                },
            )
            .optional()
            .map_err(|e| {
                OkakiError::new(
                    ErrorCode(codes::OKK_CPV_0001),
                    format!("failed to read gate acceptance: {e}"),
                )
            })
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

/// Prometheus exposition (OBS-001, design §11.1). Gauges sourced from the
/// cached engine snapshot so the endpoint answers with a dead engine.
async fn metrics_handler(State(state): State<AppState>) -> Response {
    Response::builder()
        .header(
            HeaderName::from_static("content-type"),
            "text/plain; version=0.0.4",
        )
        .body(Body::from(state.metrics.render()))
        .unwrap()
}

/// Diagnostic bundle (OBS-004/005): built from the cached snapshot when
/// the engine is dead, with secrets redacted and size/time bounded.
async fn diag_export(State(state): State<AppState>) -> Response {
    let status = state.status.lock().unwrap().clone();
    let bundle = okaki_observability::build_bundle(&BundleInput {
        versions: format!("okakid {}", env!("CARGO_PKG_VERSION")),
        compatibility_decision: status.engine_state.clone(),
        certification: status.certification.clone(),
        routes: status.routes.clone(),
        recent_errors: Vec::new(),
        advisories: Vec::new(),
        loaded_modules: Vec::new(),
        wer_data: Vec::new(),
        snapshot: None,
        engine_alive: status.ready,
        snapshot_cache: state.metrics.snapshot_cache.clone(),
        now_ms: now_unix_ms(),
        ..Default::default()
    });
    Response::builder()
        .header(HeaderName::from_static("content-type"), "application/json")
        .body(Body::from(bundle.json))
        .unwrap()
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
    /// Stable registry code for this crash kind (RT-ADMGT-004).
    code: &'static str,
    exit_code: Option<i32>,
    unix_ms: u64,
}

#[derive(Serialize)]
struct EngineView {
    phase: String,
    /// Engine process ID, or `null` when no engine is running.
    pid: Option<u32>,
    port: Option<u16>,
    restart_count: u32,
    ready: bool,
    /// Registry ID of the model currently held in VRAM, or `null` when
    /// no model is loaded (design §5.2 PB-07).
    vram_holder: Option<String>,
    last_crash: Option<CrashView>,
    /// Whether the engine is in the quarantine state.
    quarantined: bool,
    quarantine_reason: Option<String>,
    last_error_code: Option<&'static str>,
    /// Age of the cached snapshot in milliseconds, or `null` before the
    /// first fetch.
    snapshot_age_ms: Option<u64>,
    /// Whether the cached snapshot is within `READY_SNAPSHOT_MAX_AGE_MS`.
    snapshot_fresh: bool,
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

/// Confirmation body for destructive or security-sensitive calls
/// (RT-ADMGT-003, design §5.2): a missing body or a `confirm` that is not
/// `true` is a rejection, never a silent confirmation.
#[derive(Deserialize)]
struct ConfirmRequest {
    #[serde(default)]
    confirm: bool,
}

async fn admin_status(State(state): State<AppState>) -> Json<AdminStatusResponse> {
    let st = state.supervisor.status().await;
    let now = now_unix_ms();
    let ready = st.is_ready(now, READY_SNAPSHOT_MAX_AGE_MS);
    let engine = EngineView {
        phase: format!("{:?}", st.phase).to_ascii_lowercase(),
        pid: st.pid,
        port: st.port,
        restart_count: st.restart_count,
        ready,
        vram_holder: st.loaded_model.clone(),
        last_crash: st.last_crash.map(|c| CrashView {
            kind: format!("{:?}", c.kind).to_ascii_lowercase(),
            code: c.kind.code(),
            exit_code: c.exit_code,
            unix_ms: c.unix_ms,
        }),
        quarantined: st.phase == SupervisorPhase::Quarantined,
        quarantine_reason: st.quarantine_reason.clone(),
        last_error_code: st.last_error_code,
        snapshot_age_ms: st.snapshot_age_ms(now),
        snapshot_fresh: st.snapshot_fresh(now, READY_SNAPSHOT_MAX_AGE_MS),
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
    body: Option<Json<ConfirmRequest>>,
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
    State(services): State<AdmissionState>,
    body: axum::body::Bytes,
) -> Result<Json<AdmissionPlan>, (StatusCode, Json<ApiError>)> {
    let store = services.store;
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
    State(services): State<AdmissionState>,
) -> Result<Json<Vec<PlanSummary>>, (StatusCode, Json<ApiError>)> {
    let store = services.store;
    let listed = store.lock().unwrap().list_plans();
    listed
        .map(Json)
        .map_err(|err| plan_history::http_error(&err))
}

/// One recorded plan with its structured advisories, keyed by plan id
/// (PR-032).
async fn admin_admission_plan_detail(
    State(services): State<AdmissionState>,
    Path(plan_id): Path<String>,
) -> Result<Json<PlanDetailResponse>, (StatusCode, Json<ApiError>)> {
    let store = services.store;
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

/// Caller-supplied digest text for audit entries: only an exact 64-character
/// lowercase hex digest is stored verbatim; anything else is replaced with a
/// fixed-length marker so rejected apply requests cannot grow the audit table
/// without bound.
fn bounded_digest_text(digest: &str) -> String {
    const WITHHELD: &str = "<digest withheld: non-hex or oversized>";
    let is_hex = digest.len() == 64
        && digest
            .bytes()
            .all(|b| b.is_ascii_digit() || matches!(b, b'a'..=b'f'));
    if is_hex {
        digest.to_string()
    } else {
        WITHHELD.to_string()
    }
}

/// Caller-supplied plan id: recorded plan ids are UUIDv4 strings, so the
/// apply body may only carry that exact shape. Anything else is withheld
/// from audit entries with a fixed-length marker (CodeQL
/// `rust/unsafe-deserialization` hardening: loopback callers must not be
/// able to grow the audit table through arbitrary plan-id text either).
fn bounded_plan_id_text(plan_id: &str) -> String {
    const WITHHELD: &str = "<plan_id withheld: not a uuid>";
    if uuid::Uuid::parse_str(plan_id).is_ok() {
        plan_id.to_string()
    } else {
        WITHHELD.to_string()
    }
}

/// Apply request body (PR-033): the recorded plan identity plus the fully
/// observed revalidation inputs (design §6.2). `plan_digest` is the digest
/// the caller observed at dry-run time; apply is confirmed by plan id *and*
/// digest, so a caller holding a stale plan record is rejected with
/// `OKK-ADM-0006` before the daemon re-evaluates anything. The body is
/// parsed manually like dry-run, so malformed input keeps the registry-coded
/// `OKK-ADM-0002`.
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct ApplyRequestBody {
    plan_id: String,
    plan_digest: String,
    request: DryRunRequest,
}

/// Maximum accepted size of an admission apply body. Bounds the attacker-
/// controlled buffer before any deserialization runs (CodeQL
/// `rust/unsafe-deserialization` guidance): the largest legal body is a few
/// hundred bytes, so 64 KiB is generous headroom that still caps allocation.
const MAX_ADM_APPLY_BODY_BYTES: usize = 64 * 1024;

/// Strict, schema-validated deserialization of an untrusted apply body.
///
/// Applies the hardening the CodeQL `rust/unsafe-deserialization` guidance
/// recommends for loopback-facing JSON:
/// - the raw buffer is size-bounded before deserialization (`MAX_ADM_APPLY_BODY_BYTES`),
/// - the payload parses into a concrete schema (`ApplyRequestBody`) with
///   `deny_unknown_fields` on every nested request type — no polymorphic or
///   trait-object gadgets anywhere in the shape,
/// - `DryRunRequest::validate` range-checks every numeric field, and
///   malformed input fails closed with `OKK-ADM-0002` before any side effect.
fn parse_apply_body(bytes: &[u8]) -> Result<ApplyRequestBody, String> {
    if bytes.len() > MAX_ADM_APPLY_BODY_BYTES {
        return Err(format!(
            "request body exceeds {MAX_ADM_APPLY_BODY_BYTES} bytes"
        ));
    }
    serde_json::from_slice(bytes).map_err(|err| err.to_string())
}

/// Successful apply response: the applied gate record plus the re-evaluated
/// plan that reproduced the recorded digest.
#[derive(Serialize)]
struct ApplyResponse {
    plan_id: String,
    applied_at: String,
    /// The previously applied admission invalidated by this apply
    /// (RT-ADM-007), if one existed.
    invalidated_plan_id: Option<String>,
    plan: AdmissionPlan,
}

/// Apply a recorded admission plan (PR-033, RT-ADM-004..007, design §6.2):
/// revalidation recomputes the plan from the currently observed inputs and
/// the apply is rejected fail-closed unless it reproduces the recorded
/// `plan_digest` (RT-ADM-005, `OKK-ADM-0006`), is still runnable with an
/// unchanged placement (RT-ADM-004/007, `OKK-ADM-0005`), and belongs to the
/// recorded model. Success records the single applied admission — the
/// durable RT-ADM-006 load gate — superseding any previous admission.
async fn admin_admission_apply(
    State(services): State<AdmissionState>,
    body: axum::body::Bytes,
) -> Result<Json<ApplyResponse>, (StatusCode, Json<ApiError>)> {
    let rejected = |code: &'static str, status: StatusCode, message: String| {
        (status, Json(ApiError { code, message }))
    };
    let parsed: ApplyRequestBody = parse_apply_body(&body).map_err(|err| {
        rejected(
            codes::OKK_ADM_0002,
            StatusCode::UNPROCESSABLE_ENTITY,
            format!("invalid request body: {err}"),
        )
    })?;
    let audit = services.audit;
    // The digest text in an audit entry is caller-supplied on the rejection
    // path, so it is bounded before it is stored: a loopback caller replaying
    // arbitrary digest text against a recorded plan id must not be able to
    // grow the audit table without limit. Values that are not exactly 64
    // lowercase hex characters are replaced with a fixed-length marker that
    // keeps the rejection reconstructable without storing the payload.
    let audit_apply = |result: &'static str, plan_id: &str, digest: Option<&str>| {
        let bounded = digest.map(bounded_digest_text);
        let _ = audit.lock().unwrap().record(
            "operator",
            "admin.admission.apply",
            &bounded_plan_id_text(plan_id),
            result,
            None,
            bounded.as_deref(),
        );
    };
    let store = services.store;
    let store = store.lock().unwrap();
    let record = store
        .get_plan(&parsed.plan_id)
        .map_err(|err| plan_history::http_error(&err))?;
    let Some(record) = record else {
        return Err(rejected(
            codes::OKK_ADM_0004,
            StatusCode::NOT_FOUND,
            format!(
                "no admission plan with plan_id {} in the plan history",
                parsed.plan_id
            ),
        ));
    };
    // Design §6.2: apply is confirmed by plan id *and* the plan digest the
    // caller observed. A cited digest that does not match the recorded plan
    // means the caller is working from a stale plan record; reject before
    // any re-evaluation and leave the applied gate untouched (nothing
    // observable about the recorded plan failed).
    if parsed.plan_digest != record.plan_digest {
        audit_apply("rejected", &parsed.plan_id, Some(&parsed.plan_digest));
        return Err(rejected(
            codes::OKK_ADM_0006,
            StatusCode::CONFLICT,
            format!(
                "apply cites plan_digest {} but plan {} was recorded with {}",
                parsed.plan_digest, parsed.plan_id, record.plan_digest
            ),
        ));
    }
    let recorded_plan: AdmissionPlan = serde_json::from_str(&record.plan_json).map_err(|err| {
        plan_history::http_error(&OkakiError::new(
            ErrorCode(codes::OKK_ADM_0003),
            format!("persisted plan JSON is unreadable: {err}"),
        ))
    })?;
    // The invalidation-aware rejection path: a failed revalidation of the
    // plan that is currently applied clears the load gate (RT-ADM-007) so
    // no model load can run against stale numbers. Every apply rejection —
    // including a planner rejection of the observed inputs — routes through
    // here so a stale applied admission can never survive its own failed
    // revalidation.
    let reject =
        |store: &PlanHistoryStore, code: &'static str, status: StatusCode, message: String| {
            audit_apply("rejected", &parsed.plan_id, Some(code));
            if let Err(err) = store.invalidate_applied(&parsed.plan_id) {
                return plan_history::http_error(&err);
            }
            rejected(code, status, message)
        };
    // Revalidation (RT-ADM-004): evaluate the observed inputs now. A planner
    // rejection means the observed inputs themselves are invalid.
    let fresh = evaluate_plan(&parsed.request).map_err(|err| {
        reject(
            &store,
            codes::OKK_ADM_0002,
            StatusCode::UNPROCESSABLE_ENTITY,
            err.to_string(),
        )
    })?;
    if parsed.request.model_id != record.model_id {
        return Err(reject(
            &store,
            codes::OKK_ADM_0005,
            StatusCode::CONFLICT,
            format!(
                "apply request targets model {} but plan {} was recorded for model {}",
                parsed.request.model_id, parsed.plan_id, record.model_id
            ),
        ));
    }
    // RT-ADM-005: digest mismatch rejects the plan.
    if fresh.plan_digest != recorded_plan.plan_digest {
        return Err(reject(
            &store,
            codes::OKK_ADM_0006,
            StatusCode::CONFLICT,
            format!(
                "plan digest mismatch: observed inputs hash to {} but plan {} was recorded with {}",
                fresh.plan_digest, parsed.plan_id, recorded_plan.plan_digest
            ),
        ));
    }
    // RT-ADM-004: revalidation must still yield a runnable plan.
    if fresh.execution_class == okaki_admission_planner::EXECUTION_CLASS_NOT_RUNNABLE {
        return Err(reject(
            &store,
            codes::OKK_ADM_0005,
            StatusCode::CONFLICT,
            format!(
                "plan {} no longer fits the observed resources ({}), so it cannot be applied",
                parsed.plan_id,
                fresh
                    .limiting_resource
                    .as_deref()
                    .unwrap_or("unknown resource")
            ),
        ));
    }
    // RT-ADM-007: an offload-count or backend-route change under an
    // identical digest still invalidates the previous admission.
    if fresh.gpu_layers != recorded_plan.gpu_layers || fresh.backend != recorded_plan.backend {
        return Err(reject(
            &store,
            codes::OKK_ADM_0005,
            StatusCode::CONFLICT,
            format!(
                "plan {} placement changed under revalidation (gpu_layers {}->{} or backend {}->{}), so the recorded plan is stale",
                parsed.plan_id,
                recorded_plan.gpu_layers, fresh.gpu_layers,
                recorded_plan.backend, fresh.backend
            ),
        ));
    }
    let admission = AppliedAdmission {
        plan_id: parsed.plan_id.clone(),
        applied_at: rfc3339_utc(std::time::SystemTime::now()),
        model_id: parsed.request.model_id.clone(),
        model_revision: fresh.model_revision.clone(),
        plan_digest: fresh.plan_digest.clone(),
        execution_class: fresh.execution_class.clone(),
        backend: fresh.backend.clone(),
        gpu_layers: i64::try_from(fresh.gpu_layers).unwrap_or(i64::MAX),
        slots: fresh.slots,
        context_limit_tokens: fresh.context_limit_tokens,
        kv_format: parsed.request.kv_format.clone(),
    };
    let invalidated = store
        .record_applied(&admission)
        .map_err(|err| plan_history::http_error(&err))?;
    // Invariant self-check: the gate row just recorded must authorise a load
    // for this model (RT-ADM-006); a storage anomaly here fails closed.
    authorise_model_load(&store, &admission.model_id)
        .map_err(|err| plan_history::http_error(&err))?;
    // The admission gate is a security-relevant state change: record it in
    // the audit log so apply/replace history is reconstructable (PM-03).
    audit_apply("ok", &admission.plan_id, Some(&admission.plan_digest));
    Ok(Json(ApplyResponse {
        plan_id: record.plan_id.clone(),
        applied_at: admission.applied_at,
        invalidated_plan_id: invalidated.map(|a| a.plan_id),
        // The nested plan carries the *recorded* plan identity: the
        // re-evaluation is a digest-surface check, and its fresh UUID /
        // timestamp would not resolve to anything in the plan history.
        plan: AdmissionPlan {
            plan_id: record.plan_id.clone(),
            created_at: record.created_at.clone(),
            ..fresh
        },
    }))
}

/// The currently applied admission (RT-ADM-006 gate read): HTTP 404 with
/// `OKK-ADM-0004` when no admission is applied.
async fn admin_admission_applied(
    State(services): State<AdmissionState>,
) -> Result<Json<AppliedAdmission>, (StatusCode, Json<ApiError>)> {
    let store = services.store;
    let applied = store.lock().unwrap().get_applied();
    match applied.map_err(|err| plan_history::http_error(&err))? {
        Some(admission) => Ok(Json(admission)),
        None => Err((
            StatusCode::NOT_FOUND,
            Json(ApiError {
                code: codes::OKK_ADM_0004,
                message: "no admission is currently applied".to_string(),
            }),
        )),
    }
}

/// RT-ADM-006 load-only-after-admission gate. The model load path (engine
/// lifecycle `Load`, wired with the serving milestones) must obtain the
/// applied admission for the model from here before loading; there is no
/// bypass. Fails closed with `OKK-ADM-0007` when no admission is applied or
/// the applied admission belongs to a different model.
fn authorise_model_load(
    store: &PlanHistoryStore,
    model_id: &str,
) -> Result<AppliedAdmission, OkakiError> {
    match store.get_applied()? {
        Some(admission) if admission.model_id == model_id => Ok(admission),
        Some(admission) => Err(OkakiError::new(
            ErrorCode(codes::OKK_ADM_0007),
            format!(
                "applied admission {} covers model {} but model {model_id} was requested",
                admission.plan_id, admission.model_id
            ),
        )),
        None => Err(OkakiError::new(
            ErrorCode(codes::OKK_ADM_0007),
            format!(
                "model {model_id} has no applied admission; admission must succeed before load"
            ),
        )),
    }
}

/// Admission routes carry only the plan-history store and the audit store:
/// no supervisor, registry, or engine handle, so the surface cannot touch
/// engine state (design §6.2). Apply records the admission gate row that the
/// future model load path consults (RT-ADM-006) and the audit entry that
/// keeps admission mutations reconstructable (PM-03).
fn admission_router(services: AdmissionState) -> Router {
    // Every admission request body is loopback-operator input; bound it at
    // the transport layer as well as inside `parse_apply_body` so neither
    // POST route can be made to buffer an arbitrarily large payload.
    Router::new()
        .route("/dry-run", post(admin_admission_dry_run))
        .route("/apply", post(admin_admission_apply))
        .route("/applied", get(admin_admission_applied))
        .route("/plans", get(admin_admission_plans))
        .route("/plans/{plan_id}", get(admin_admission_plan_detail))
        .layer(axum::extract::DefaultBodyLimit::max(
            MAX_ADM_APPLY_BODY_BYTES,
        ))
        .with_state(services)
}

/// Model-acquisition PRECHECK surface (PR-058, design §8): the deterministic
/// pre-download gate and the audited gated-model acknowledgment (PM-01).
/// Both endpoints append a hash-chained audit record; the precheck endpoint
/// never starts a download, so nothing here touches the network or the
/// filesystem beyond the acceptance store.
fn model_router(services: ModelSurfaceState) -> Router {
    Router::new()
        .route("/precheck", post(admin_model_precheck))
        .route("/gate-acceptance", post(admin_model_gate_acceptance))
        .layer(axum::extract::DefaultBodyLimit::max(
            MAX_ADM_APPLY_BODY_BYTES,
        ))
        .with_state(services)
}

/// Loopback JSON-only guard for the model-acquisition surface (PR-058
/// review, SEC-005): require `Content-Type: application/json` and reject a
/// non-loopback `Origin`. A browser form post cannot carry a JSON content
/// type without a CORS preflight that this loopback-only service never
/// answers, and any fetch that carries an `Origin` must be same-machine, so
/// operator consent cannot be forged cross-origin. Non-browser callers
/// (okakictl) send explicit JSON and are unaffected.
fn ensure_local_json_request(
    headers: &axum::http::HeaderMap,
) -> Result<(), (StatusCode, Json<ApiError>)> {
    use axum::http::header::{CONTENT_TYPE, ORIGIN};
    let deny = |message: String| {
        (
            StatusCode::FORBIDDEN,
            Json(ApiError {
                code: codes::OKK_CPV_0001,
                message,
            }),
        )
    };
    let is_json_media_type = headers
        .get(CONTENT_TYPE)
        .and_then(|v| v.to_str().ok())
        .is_some_and(|value| {
            // RFC 9110 §8.3.1: the media type itself is case-insensitive and
            // may carry parameters after `;` (e.g. `application/json;
            // charset=utf-8`). Only the type token is compared; parameters
            // cannot smuggle a form encoding past this guard.
            value
                .split(';')
                .next()
                .is_some_and(|mime| mime.trim().eq_ignore_ascii_case("application/json"))
        });
    if !is_json_media_type {
        return Err(deny(
            "this endpoint requires Content-Type: application/json".to_string(),
        ));
    }
    if let Some(origin) = headers.get(ORIGIN).and_then(|v| v.to_str().ok()) {
        let host = origin
            .split("://")
            .nth(1)
            .map(|rest| {
                if let Some(stripped) = rest.strip_prefix('[') {
                    stripped.split(']').next().unwrap_or_default().to_string()
                } else {
                    rest.split(':').next().unwrap_or_default().to_string()
                }
            })
            .unwrap_or_default();
        if !["127.0.0.1", "::1", "localhost"].contains(&host.as_str()) {
            return Err(deny(
                "cross-origin requests are rejected on the loopback-only control plane".to_string(),
            ));
        }
    }
    Ok(())
}

/// One PRECHECK evaluation (design §8 step 2, RT-MOD-002). Malformed bodies
/// are 422 with OKK-CPV-0001; an evaluation outcome is never an HTTP error —
/// a rejection is a 200 report whose `findings`/`rejection_code` carry the
/// registry codes. Every evaluation is audited pass or reject.
async fn admin_model_precheck(
    State(services): State<ModelSurfaceState>,
    headers: axum::http::HeaderMap,
    body: axum::body::Bytes,
) -> Result<Json<PrecheckResponse>, (StatusCode, Json<ApiError>)> {
    ensure_local_json_request(&headers)?;
    let req: PrecheckBody = serde_json::from_slice(&body).map_err(|err| {
        (
            StatusCode::UNPROCESSABLE_ENTITY,
            Json(ApiError {
                code: codes::OKK_CPV_0001,
                message: format!("invalid request body: {err}"),
            }),
        )
    })?;

    // A named acceptance is verified against the audited store; a body that
    // embeds acceptance fields directly is not accepted (no self-issued
    // acceptance, PM-01).
    let mut acceptance = None;
    if let Some(id) = req.acceptance_id.as_deref() {
        acceptance = Some(
            services
                .models
                .lock()
                .unwrap()
                .get_acceptance(id)
                .map_err(|err| {
                    (
                        StatusCode::INTERNAL_SERVER_ERROR,
                        Json(ApiError {
                            code: err.code.get(),
                            message: err.message.clone(),
                        }),
                    )
                })?
                .ok_or((
                    StatusCode::CONFLICT,
                    Json(ApiError {
                        code: codes::OKK_MDL_GATE_ACCEPTANCE_REQUIRED,
                        message: format!("gate acceptance `{id}` was not found in the model store"),
                    }),
                ))?,
        );
    }

    let report = evaluate_precheck(&req.request, acceptance.as_ref());
    let response = PrecheckResponse::from_report(report);

    let detail = if response.passed {
        "precheck passed".to_string()
    } else {
        response
            .findings
            .iter()
            .map(|f| format!("{}: {}", f.code, f.detail))
            .collect::<Vec<_>>()
            .join("; ")
    };
    let _ = services.audit.lock().unwrap().record(
        "operator",
        "models.precheck",
        &req.request.source_ref,
        if response.passed {
            "passed"
        } else {
            "rejected"
        },
        None,
        Some(&detail),
    );

    Ok(Json(response))
}

/// Records an operator's explicit acceptance of a gated model's terms
/// (PM-01): the audit entry and the store row are written together, and the
/// returned `acceptance_id` is the only handle PRECHECK honors. The
/// timestamp is minted here so the audit record and the store cannot drift.
async fn admin_model_gate_acceptance(
    State(services): State<ModelSurfaceState>,
    headers: axum::http::HeaderMap,
    body: axum::body::Bytes,
) -> Result<Json<GateAcceptanceResponse>, (StatusCode, Json<ApiError>)> {
    ensure_local_json_request(&headers)?;
    let req: GateAcceptanceBody = serde_json::from_slice(&body).map_err(|err| {
        (
            StatusCode::UNPROCESSABLE_ENTITY,
            Json(ApiError {
                code: codes::OKK_CPV_0001,
                message: format!("invalid request body: {err}"),
            }),
        )
    })?;
    if req.source_ref.trim().is_empty() || req.accepted_by.trim().is_empty() {
        let _ = services.audit.lock().unwrap().record(
            "operator",
            "models.accept_gate",
            &req.source_ref,
            "rejected",
            None,
            Some("source_ref and accepted_by are required"),
        );
        return Err((
            StatusCode::BAD_REQUEST,
            Json(ApiError {
                code: codes::OKK_CPV_0001,
                message: "source_ref and accepted_by are required".to_string(),
            }),
        ));
    }

    let acceptance = GateAcceptance {
        acceptance_id: format!("acc-{}", Uuid::new_v4()),
        source_ref: req.source_ref.clone(),
        accepted_by: req.accepted_by.clone(),
        accepted_at_unix_ms: now_unix_ms(),
    };

    // Audit-first, fail-closed (PR-058 review): the acceptance id is only
    // returned once the hash-chained audit entry exists. A failed store
    // write is corrected by an appended `rejected` entry, so the trail can
    // never claim an acceptance that was not committed.
    if let Err(err) = services.audit.lock().unwrap().record(
        "operator",
        "models.accept_gate",
        &req.source_ref,
        "recorded",
        None,
        Some(&format!(
            "operator {} accepted gated terms; acceptance {}",
            req.accepted_by, acceptance.acceptance_id
        )),
    ) {
        return Err((
            StatusCode::INTERNAL_SERVER_ERROR,
            Json(ApiError {
                code: codes::OKK_CPV_0001,
                message: format!(
                    "audit append failed; acceptance was not recorded: {}",
                    err.message
                ),
            }),
        ));
    }

    if let Err(err) = services
        .models
        .lock()
        .unwrap()
        .record_acceptance(&acceptance)
    {
        let _ = services.audit.lock().unwrap().record(
            "operator",
            "models.accept_gate",
            &req.source_ref,
            "rejected",
            None,
            Some(&format!(
                "store write failed; acceptance {} was not recorded ({})",
                acceptance.acceptance_id, err.message
            )),
        );
        return Err((
            StatusCode::INTERNAL_SERVER_ERROR,
            Json(ApiError {
                code: err.code.get(),
                message: format!("failed to persist acceptance: {}", err.message),
            }),
        ));
    }

    Ok(Json(GateAcceptanceResponse {
        acceptance_id: acceptance.acceptance_id,
        source_ref: acceptance.source_ref,
    }))
}

/// The operator input for one PRECHECK evaluation (PR-058). Mirrors the
/// precheck crate's request; the optional `acceptance_id` names a previously
/// audited acceptance that PRECHECK verifies in the model store. The body
/// parses into this concrete schema only — no polymorphic or trait-object
/// serde target — and the route is size-bounded by `DefaultBodyLimit`
/// (`MAX_ADM_APPLY_BODY_BYTES`); `PrecheckRequest` carries
/// `deny_unknown_fields`, so the nested schema stays closed. The wrapper
/// itself cannot carry `deny_unknown_fields` because `flatten` collects
/// unrecognized keys into a catch-all map; that residual map accepts only
/// plain JSON values and is dropped after parsing (CodeQL
/// `rust/unsafe-deserialization` hardening).
#[derive(Deserialize)]
struct PrecheckBody {
    #[serde(flatten)]
    request: PrecheckRequest,
    #[serde(default)]
    acceptance_id: Option<String>,
}

/// The gated-model acknowledgment the operator submits through the audited
/// CLI/console flow (PM-01). Credentials are never part of this body or the
/// audit record (RT-MOD-010, SEC-005).
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct GateAcceptanceBody {
    source_ref: String,
    accepted_by: String,
}

#[derive(Serialize)]
struct GateAcceptanceResponse {
    acceptance_id: String,
    source_ref: String,
}

/// The precheck result as returned and audited: the report plus the code
/// the transport surface reports (first finding, when rejected).
#[derive(Serialize)]
struct PrecheckResponse {
    passed: bool,
    findings: Vec<PrecheckFinding>,
    #[serde(skip_serializing_if = "Option::is_none")]
    rejection_code: Option<String>,
}

impl PrecheckResponse {
    fn from_report(report: PrecheckReport) -> Self {
        Self {
            passed: report.passed,
            rejection_code: okaki_precheck::primary_rejection_code(&report),
            findings: report.findings,
        }
    }
}

/// Maps a staging-crate error onto its registry HTTP mapping (RT-MOD-003,
/// RT-MOD-009): id-shape failures 422, absent entries 404, corrupt
/// state 409, I/O failure 500 — all carrying the registry code.
fn staging_http_error(err: StagingError) -> (StatusCode, Json<ApiError>) {
    let status = match &err {
        StagingError::IdInvalid(_) => StatusCode::UNPROCESSABLE_ENTITY,
        StagingError::Absent(_) => StatusCode::NOT_FOUND,
        StagingError::Corrupt { .. } => StatusCode::CONFLICT,
        StagingError::Io { .. } => StatusCode::INTERNAL_SERVER_ERROR,
    };
    (
        status,
        Json(ApiError {
            code: err.code().0,
            message: err.to_string(),
        }),
    )
}

/// GET /admin/v1/staging — discover partial downloads and their age status
/// (RT-MOD-009). Corrupt entries are reported with `corrupt: true` rather
/// than hidden, so an operator always sees what is on disk.
async fn admin_staging_list(
    State(services): State<StagingState>,
) -> Result<Json<serde_json::Value>, (StatusCode, Json<ApiError>)> {
    let entries: Vec<StagingEntry> = services
        .area
        .lock()
        .unwrap()
        .list(now_unix_ms())
        .map_err(staging_http_error)?;
    Ok(Json(serde_json::json!({ "entries": entries })))
}

/// Removal requires an explicit named `confirm: true` (SEC-005). The field
/// is required (no serde default), so an object without an explicit boolean
/// `confirm` — `{}`, missing keys, wrong types, unknown keys — is a parse
/// failure that lands in the audited malformed-request rejection, never a
/// silent confirmation. Only the empty body short-circuits before parsing,
/// as a confirmation rejection. Note: serde also maps sequence-shaped JSON
/// (e.g. `[true]`) onto named-field structs positionally, so the handler
/// additionally requires the body to be a JSON object before parsing.
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct StagingRemoveBody {
    confirm: bool,
}

/// True only when the raw body is a JSON object. Guards the deserialization
/// above against positional sequence shapes, which serde would otherwise
/// accept as field values (`[true]` → `confirm = true`).
fn is_json_object(body: &[u8]) -> bool {
    serde_json::from_slice::<serde_json::Value>(body)
        .map(|value| value.is_object())
        .unwrap_or(false)
}

/// DELETE /admin/v1/staging/{id} — remove a partial download or corrupt
/// entry (RT-MOD-009, design §5.2). Destructive, so it requires an explicit
/// confirm, and every outcome — rejection included — is audit-logged.
async fn admin_staging_remove(
    State(services): State<StagingState>,
    Path(id): Path<String>,
    body: Bytes,
) -> Result<Json<serde_json::Value>, (StatusCode, Json<ApiError>)> {
    // Confirmation first, so nothing touches disk without an explicit
    // `confirm: true`. An empty body is a confirmation rejection, but a
    // malformed body is a parse failure that must *also* be audited —
    // rejected attempts are never silent.
    let confirm = if body.is_empty() {
        false
    } else if !is_json_object(&body) {
        // Sequence shapes and scalars are malformed for this endpoint: they
        // must never be interpreted as positional confirmations.
        let _ = services.audit.lock().unwrap().record(
            "operator",
            "admin.staging.remove",
            &id,
            "rejected",
            None,
            Some("malformed request body (OKK-MDL-STAGING-REQUEST-MALFORMED)"),
        );
        return Err((
            StatusCode::BAD_REQUEST,
            Json(ApiError {
                code: codes::OKK_MDL_STAGING_REQUEST_MALFORMED,
                message: "request body must be a JSON object for this endpoint".to_string(),
            }),
        ));
    } else {
        match serde_json::from_slice::<StagingRemoveBody>(&body) {
            Ok(parsed) => parsed.confirm,
            Err(_) => {
                let _ = services.audit.lock().unwrap().record(
                    "operator",
                    "admin.staging.remove",
                    &id,
                    "rejected",
                    None,
                    Some("malformed request body (OKK-MDL-STAGING-REQUEST-MALFORMED)"),
                );
                return Err((
                    StatusCode::BAD_REQUEST,
                    Json(ApiError {
                        code: codes::OKK_MDL_STAGING_REQUEST_MALFORMED,
                        message: "request body is not valid JSON for this endpoint".to_string(),
                    }),
                ));
            }
        }
    };
    if !confirm {
        let _ = services.audit.lock().unwrap().record(
            "operator",
            "admin.staging.remove",
            &id,
            "rejected",
            None,
            Some("confirm=true required (OKK-ADM-0001)"),
        );
        return Err((
            StatusCode::BAD_REQUEST,
            Json(ApiError {
                code: codes::OKK_ADM_0001,
                message: "staging removal requires confirm=true in the JSON body".to_string(),
            }),
        ));
    }
    // Audit-before-effect: the removal is logged before it happens, so a
    // successful removal can never exist without its audit entry
    // (RT-ADMGT-003). An audit write failure aborts the request untouched.
    if services
        .audit
        .lock()
        .unwrap()
        .record(
            "operator",
            "admin.staging.remove",
            &id,
            "initiated",
            None,
            None,
        )
        .is_err()
    {
        return Err((
            StatusCode::INTERNAL_SERVER_ERROR,
            Json(ApiError {
                code: codes::OKK_CPV_0001,
                message: "audit log write failed; staging removal not performed".to_string(),
            }),
        ));
    }
    match services.area.lock().unwrap().remove(&id) {
        Ok(bytes_reclaimed) => {
            let _ = services.audit.lock().unwrap().record(
                "operator",
                "admin.staging.remove",
                &id,
                "ok",
                None,
                Some(&bytes_reclaimed.to_string()),
            );
            Ok(Json(serde_json::json!({
                "status": "removed",
                "id": id,
                "bytes_reclaimed": bytes_reclaimed,
            })))
        }
        Err(err) => {
            let _ = services.audit.lock().unwrap().record(
                "operator",
                "admin.staging.remove",
                &id,
                "rejected",
                None,
                Some(&err.to_string()),
            );
            Err(staging_http_error(err))
        }
    }
}

/// Staging-maintenance routes carry the staging area and the audit store
/// only — no supervisor, registry, or engine handle (RT-MOD-009). Removal is
/// the sole mutation and follows the confirmation convention of
/// `admin_engine_reset` (RT-ADMGT-003).
fn staging_router(services: StagingState) -> Router {
    Router::new()
        .route("/", get(admin_staging_list))
        .route("/{id}", delete(admin_staging_remove))
        .with_state(services)
}

/// A registry row as served by the management API: manifest identity fields
/// plus the aliases currently resolving to it (RT-ADMGT-002).
#[derive(Serialize)]
struct ModelRecordResponse {
    model_id: String,
    source_url: String,
    immutable_revision: String,
    manifest_digest: String,
    format: String,
    #[serde(skip_serializing_if = "Option::is_none")]
    quantization: Option<String>,
    registered_at_unix_ms: u64,
    aliases: Vec<String>,
}

/// The cached engine-reported model geometry (RT-ADM-002) as served by the
/// management API, with its digest so an operator can pin it.
#[derive(Serialize)]
struct CachedSummaryView {
    architecture: String,
    block_count: u32,
    embedding_length: u32,
    vocabulary_size: u32,
    context_length: u32,
    per_layer_weight_bytes: u64,
    non_layer_weight_bytes: u64,
    summary_digest: String,
}

impl From<CachedSummary> for CachedSummaryView {
    fn from(summary: CachedSummary) -> Self {
        Self {
            architecture: summary.summary.architecture,
            block_count: summary.summary.block_count,
            embedding_length: summary.summary.embedding_length,
            vocabulary_size: summary.summary.vocabulary_size,
            context_length: summary.summary.context_length,
            per_layer_weight_bytes: summary.summary.per_layer_weight_bytes,
            non_layer_weight_bytes: summary.summary.non_layer_weight_bytes,
            summary_digest: summary.summary_digest,
        }
    }
}

/// The applied admission (when it targets the model) that gates
/// `load`/`unload` (RT-ADM-006).
#[derive(Serialize)]
struct AppliedAdmissionView {
    plan_id: String,
    plan_digest: String,
    model_id: String,
    applied_at: String,
}

impl From<&AppliedAdmission> for AppliedAdmissionView {
    fn from(admission: &AppliedAdmission) -> Self {
        Self {
            plan_id: admission.plan_id.clone(),
            plan_digest: admission.plan_digest.clone(),
            model_id: admission.model_id.clone(),
            applied_at: admission.applied_at.clone(),
        }
    }
}

#[derive(Serialize)]
struct ModelStatusResponse {
    #[serde(flatten)]
    model: ModelRecordResponse,
    cached_summary: Option<CachedSummaryView>,
    applied_admission: Option<AppliedAdmissionView>,
}

/// The `import` request: a READY manifest validated by the registration
/// crate plus the staged directory that holds its verified bytes (design
/// §8 steps 4-5). The body parses into a closed schema and is size-bounded
/// like every other operator JSON surface.
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct ModelImportBody {
    manifest: ReadyManifest,
    staged_dir: String,
}

#[derive(Serialize)]
struct ModelLoadResponse {
    model_id: String,
    model_revision: String,
}

/// Destructive-delete confirmation (RT-ADMGT-003), following the
/// `admin_engine_reset` convention: a missing or false `confirm` is refused.
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct ModelDeleteBody {
    #[serde(default)]
    confirm: bool,
}

/// The alias-switch body: the canonical model ID the alias must resolve to
/// (design §5.2 `/admin/v1/aliases/{alias}`).
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct AliasSwitchBody {
    model_id: String,
    /// Redirecting an alias changes what every future request resolves to;
    /// security-sensitive, so it requires the explicit `confirm` (RT-ADMGT-003).
    #[serde(default)]
    confirm: bool,
}

/// Maps a registration-crate error onto its registry HTTP mapping (design
/// §5.1): manifest/summary rejections 422, absent rows 404, digest and ID
/// conflicts 409, storage failures 500 — all carrying the registry code.
fn registry_http_error(err: RegistrationError) -> (StatusCode, Json<ApiError>) {
    let status = match &err {
        RegistrationError::ManifestInvalid { .. } | RegistrationError::SummaryInvalid { .. } => {
            StatusCode::UNPROCESSABLE_ENTITY
        }
        RegistrationError::FileAbsent { .. } | RegistrationError::NotFound { .. } => {
            StatusCode::NOT_FOUND
        }
        RegistrationError::DigestMismatch { .. }
        | RegistrationError::Conflict { .. }
        | RegistrationError::SummaryConflict { .. } => StatusCode::CONFLICT,
        RegistrationError::Io { .. } => StatusCode::INTERNAL_SERVER_ERROR,
    };
    (
        status,
        Json(ApiError {
            code: err.code().get(),
            message: err.to_string(),
        }),
    )
}

fn plan_store_http_error(err: OkakiError) -> (StatusCode, Json<ApiError>) {
    (
        StatusCode::INTERNAL_SERVER_ERROR,
        Json(ApiError {
            code: err.code.get(),
            message: err.message,
        }),
    )
}

/// Maps a failed engine lifecycle call (load/unload) onto the registry's
/// 502 mapping for `OKK-ENG-MODEL-CALL-FAILED`. Fail closed: an engine
/// failure is never swallowed, retried silently, or rewritten to success.
fn engine_call_http_error(status: tonic::Status) -> (StatusCode, Json<ApiError>) {
    (
        StatusCode::BAD_GATEWAY,
        Json(ApiError {
            code: codes::OKK_ENG_MODEL_CALL_FAILED,
            message: status.message().to_string(),
        }),
    )
}

fn model_not_found(model_id: &str) -> (StatusCode, Json<ApiError>) {
    (
        StatusCode::NOT_FOUND,
        Json(ApiError {
            code: codes::OKK_MDL_REG_NOT_FOUND,
            message: format!("model '{model_id}' is not registered READY"),
        }),
    )
}

/// The RT-ADM-006 gate refusal: `load`/`unload` require an applied
/// admission for the model; without one the control plane has no permission
/// proof to act on.
fn admission_gate_error(model_id: &str) -> (StatusCode, Json<ApiError>) {
    (
        StatusCode::CONFLICT,
        Json(ApiError {
            code: codes::OKK_ADM_0007,
            message: format!(
                "no admission plan is applied; '{model_id}' cannot be loaded or unloaded (RT-ADM-006)"
            ),
        }),
    )
}

fn model_record(
    registry: &ModelRegistry,
    model: &RegisteredModel,
) -> Result<ModelRecordResponse, (StatusCode, Json<ApiError>)> {
    Ok(ModelRecordResponse {
        model_id: model.model_id.clone(),
        source_url: model.manifest.source_url.clone(),
        immutable_revision: model.manifest.immutable_revision.clone(),
        manifest_digest: model.manifest_digest.clone(),
        format: model.manifest.format.clone(),
        quantization: model.manifest.quantization.clone(),
        registered_at_unix_ms: model.registered_at_unix_ms,
        aliases: registry
            .aliases_for(&model.model_id)
            .map_err(registry_http_error)?,
    })
}

/// GET /admin/v1/profiles — runtime profile catalog (PR-075..077,
/// RT-QI-001..009). The BEST_EFFORT allowlist starts empty (revision 0):
/// entries are operator-authored policy, not daemon defaults.
async fn admin_profiles() -> Json<serde_json::Value> {
    use okaki_runtime_profile::PROHIBITED_FIELDS;
    Json(serde_json::json!({
        "profiles": [
            { "name": "EXACT", "semantics": "reject any identity deviation" },
            { "name": "PERFORMANCE", "semantics": "preserve identity; placement free" },
            { "name": "CAPACITY", "semantics": "preserve identity; placement free" },
            { "name": "BEST_EFFORT", "semantics": "defer to allowlist; authorization required" },
            { "name": "MANUAL", "semantics": "explicit administrator values" },
        ],
        "allowlist": okaki_runtime_profile::Allowlist::default(),
        "prohibited_fields": PROHIBITED_FIELDS.iter().map(|f| f.as_str()).collect::<Vec<_>>(),
    }))
}

/// POST /admin/v1/profiles/evaluate — evaluate a candidate against an
/// identity under a profile (PR-075). `BEST_EFFORT` returns
/// `allowlist_required` and never auto-accepts (RT-QI-001).
async fn admin_profiles_evaluate(
    Json(body): Json<serde_json::Value>,
) -> Result<Json<serde_json::Value>, (StatusCode, Json<ApiError>)> {
    let bad = |msg: String| {
        (
            StatusCode::UNPROCESSABLE_ENTITY,
            Json(ApiError {
                code: codes::OKK_CPV_0001,
                message: msg,
            }),
        )
    };
    let profile = serde_json::from_value::<okaki_runtime_profile::RuntimeProfile>(
        body.get("profile")
            .cloned()
            .ok_or_else(|| bad("missing profile".into()))?,
    )
    .map_err(|err| bad(format!("invalid profile: {err}")))?;
    let identity = serde_json::from_value::<okaki_runtime_profile::RequestIdentity>(
        body.get("identity")
            .cloned()
            .ok_or_else(|| bad("missing identity".into()))?,
    )
    .map_err(|err| bad(format!("invalid identity: {err}")))?;
    let candidate = serde_json::from_value::<okaki_runtime_profile::Candidate>(
        body.get("candidate")
            .cloned()
            .ok_or_else(|| bad("missing candidate".into()))?,
    )
    .map_err(|err| bad(format!("invalid candidate: {err}")))?;
    let decision = okaki_runtime_profile::evaluate(profile, &identity, &candidate);
    Ok(Json(match decision {
        okaki_runtime_profile::Decision::Accept => serde_json::json!({ "decision": "accept" }),
        okaki_runtime_profile::Decision::Reject(reason) => {
            serde_json::json!({ "decision": "reject", "reason": reason })
        }
        okaki_runtime_profile::Decision::AllowlistRequired => {
            serde_json::json!({ "decision": "allowlist_required" })
        }
    }))
}

/// GET /admin/v1/models — every READY registry row (RT-ADMGT-002).
async fn admin_models_list(
    State(services): State<ModelRegistryState>,
) -> Result<Json<serde_json::Value>, (StatusCode, Json<ApiError>)> {
    let registry = services.registry.lock().unwrap();
    let models = registry.list().map_err(registry_http_error)?;
    let mut records = Vec::with_capacity(models.len());
    for model in &models {
        records.push(model_record(&registry, model)?);
    }
    Ok(Json(serde_json::json!({ "models": records })))
}

/// POST /admin/v1/models — commit a staged, verified model into the
/// registry (RT-MOD-005/006, RT-ADMGT-002). Registration is idempotent for
/// identical manifests and every outcome is audited.
async fn admin_models_import(
    State(services): State<ModelRegistryState>,
    headers: axum::http::HeaderMap,
    body: Bytes,
) -> Result<Json<ModelRecordResponse>, (StatusCode, Json<ApiError>)> {
    ensure_local_json_request(&headers)?;
    let req: ModelImportBody = serde_json::from_slice(&body).map_err(|err| {
        (
            StatusCode::UNPROCESSABLE_ENTITY,
            Json(ApiError {
                code: codes::OKK_CPV_0001,
                message: format!("invalid request body: {err}"),
            }),
        )
    })?;
    let staged_dir = PathBuf::from(&req.staged_dir);
    if !staged_dir.is_absolute() {
        return Err((
            StatusCode::UNPROCESSABLE_ENTITY,
            Json(ApiError {
                code: codes::OKK_MDL_REG_MANIFEST_INVALID,
                message: "staged_dir must be an absolute path (SEC-007)".to_string(),
            }),
        ));
    }
    let model_id = req.manifest.model_id.clone();
    let registered = {
        let registry = services.registry.lock().unwrap();
        registry
            .register(&req.manifest, &staged_dir, &services.models_root)
            .map_err(|err| {
                let _ = services.audit.lock().unwrap().record(
                    "operator",
                    "admin.models.import",
                    &model_id,
                    "rejected",
                    None,
                    Some(&err.to_string()),
                );
                registry_http_error(err)
            })?
    };
    services
        .audit
        .lock()
        .unwrap()
        .record(
            "operator",
            "admin.models.import",
            &registered.model_id,
            "ok",
            None,
            Some(&format!("manifest digest {}", registered.manifest_digest)),
        )
        .map_err(|err| {
            (
                StatusCode::INTERNAL_SERVER_ERROR,
                Json(ApiError {
                    code: err.code.get(),
                    message: format!(
                        "audit append failed; import result not recorded: {}",
                        err.message
                    ),
                }),
            )
        })?;
    let registry = services.registry.lock().unwrap();
    Ok(Json(model_record(&registry, &registered)?))
}

/// GET /admin/v1/models/{model_id}/status — the registry row, its aliases,
/// the cached engine-reported geometry, and the applied admission that
/// gates load/unload (RT-ADMGT-002).
async fn admin_models_status(
    State(services): State<ModelRegistryState>,
    Path(model_id): Path<String>,
) -> Result<Json<ModelStatusResponse>, (StatusCode, Json<ApiError>)> {
    let registry = services.registry.lock().unwrap();
    let model = registry
        .get(&model_id)
        .map_err(registry_http_error)?
        .ok_or_else(|| model_not_found(&model_id))?;
    let cached_summary = registry
        .summary(&model.model_id)
        .map_err(registry_http_error)?
        .map(CachedSummaryView::from);
    let record = model_record(&registry, &model)?;
    drop(registry);
    let applied_admission = services
        .plans
        .lock()
        .unwrap()
        .get_applied()
        .map_err(plan_store_http_error)?
        .filter(|admission| admission.model_id.eq_ignore_ascii_case(&model.model_id))
        .map(|admission| AppliedAdmissionView::from(&admission));
    Ok(Json(ModelStatusResponse {
        model: record,
        cached_summary,
        applied_admission,
    }))
}

/// DELETE /admin/v1/models/{model_id} — unregister a READY model and
/// remove its committed directory (RT-ADMGT-002). Confirmation is required
/// (RT-ADMGT-003), and a model referenced by the applied admission is
/// refused 409 `OKK-MDL-REG-IN-USE` (RT-ADM-004): unload and invalidate
/// that admission first.
async fn admin_models_delete(
    State(services): State<ModelRegistryState>,
    Path(model_id): Path<String>,
    headers: axum::http::HeaderMap,
    body: Bytes,
) -> Result<Json<serde_json::Value>, (StatusCode, Json<ApiError>)> {
    ensure_local_json_request(&headers)?;
    let req: ModelDeleteBody = serde_json::from_slice(&body).map_err(|err| {
        (
            StatusCode::UNPROCESSABLE_ENTITY,
            Json(ApiError {
                code: codes::OKK_CPV_0001,
                message: format!("invalid request body: {err}"),
            }),
        )
    })?;
    if !req.confirm {
        let _ = services.audit.lock().unwrap().record(
            "operator",
            "admin.models.delete",
            &model_id,
            "rejected",
            None,
            Some("confirm=true required (OKK-ADM-0001)"),
        );
        return Err((
            StatusCode::BAD_REQUEST,
            Json(ApiError {
                code: codes::OKK_ADM_0001,
                message: "model delete requires confirm=true in the JSON body".to_string(),
            }),
        ));
    }
    let registered = {
        let registry = services.registry.lock().unwrap();
        match registry.get(&model_id).map_err(registry_http_error)? {
            Some(model) => model,
            None => return Err(model_not_found(&model_id)),
        }
    };
    let applied = services
        .plans
        .lock()
        .unwrap()
        .get_applied()
        .map_err(plan_store_http_error)?;
    if let Some(admission) = &applied {
        if admission
            .model_id
            .eq_ignore_ascii_case(&registered.model_id)
        {
            let _ = services.audit.lock().unwrap().record(
                "operator",
                "admin.models.delete",
                &registered.model_id,
                "rejected",
                None,
                Some("model is referenced by the applied admission"),
            );
            return Err((
                StatusCode::CONFLICT,
                Json(ApiError {
                    code: codes::OKK_MDL_REG_IN_USE,
                    message: format!(
                        "model '{}' is referenced by applied admission plan '{}'; unload it and invalidate the admission first",
                        registered.model_id, admission.plan_id
                    ),
                }),
            ));
        }
    }
    let removed = services
        .registry
        .lock()
        .unwrap()
        .unregister(&registered.model_id, &services.models_root)
        .map_err(|err| {
            let _ = services.audit.lock().unwrap().record(
                "operator",
                "admin.models.delete",
                &registered.model_id,
                "rejected",
                None,
                Some(&err.to_string()),
            );
            registry_http_error(err)
        })?;
    match removed {
        Some(removed) => {
            services
                .audit
                .lock()
                .unwrap()
                .record(
                    "operator",
                    "admin.models.delete",
                    &removed.model_id,
                    "ok",
                    None,
                    Some(&format!("manifest digest {}", removed.manifest_digest)),
                )
                .map_err(|err| {
                    (
                        StatusCode::INTERNAL_SERVER_ERROR,
                        Json(ApiError {
                            code: err.code.get(),
                            message: format!(
                                "audit append failed; delete result not recorded: {}",
                                err.message
                            ),
                        }),
                    )
                })?;
            Ok(Json(serde_json::json!({
                "status": "removed",
                "model_id": removed.model_id,
            })))
        }
        None => Err(model_not_found(&model_id)),
    }
}

/// POST /admin/v1/models/{model_id}/load — issue the engine Load lifecycle
/// command with the OD-12 locator resolved from the registry row (registry
/// ID + committed file path + SHA-256; DEC-20261218-02). The applied
/// admission is the permission proof (RT-ADM-006): load is refused 409
/// `OKK-ADM-0007` when no admission is applied or it targets another model.
async fn admin_models_load(
    State(services): State<ModelRegistryState>,
    Path(model_id): Path<String>,
    headers: axum::http::HeaderMap,
) -> Result<Json<ModelLoadResponse>, (StatusCode, Json<ApiError>)> {
    ensure_local_json_request(&headers)?;
    let admission = match services
        .plans
        .lock()
        .unwrap()
        .get_applied()
        .map_err(plan_store_http_error)?
    {
        None => return Err(admission_gate_error(&model_id)),
        Some(admission) if !admission.model_id.eq_ignore_ascii_case(&model_id) => {
            let _ = services.audit.lock().unwrap().record(
                "operator",
                "admin.models.load",
                &model_id,
                "rejected",
                None,
                Some("the applied admission targets another model"),
            );
            return Err((
                StatusCode::CONFLICT,
                Json(ApiError {
                    code: codes::OKK_ADM_0007,
                    message: format!(
                        "applied admission plan '{}' targets model '{}', not '{model_id}'",
                        admission.plan_id, admission.model_id
                    ),
                }),
            ));
        }
        Some(admission) => admission,
    };
    let registered = {
        let registry = services.registry.lock().unwrap();
        registry
            .get(&model_id)
            .map_err(registry_http_error)?
            .ok_or_else(|| model_not_found(&model_id))?
    };
    // The GGUF payload file is the engine's load target; a manifest without
    // one cannot be loaded and is refused 422 rather than guessed (fail
    // closed, RT-MOD-004).
    let gguf = registered
        .manifest
        .files
        .iter()
        .find(|file| file.relative_path.to_ascii_lowercase().ends_with(".gguf"))
        .ok_or_else(|| {
            (
                StatusCode::UNPROCESSABLE_ENTITY,
                Json(ApiError {
                    code: codes::OKK_MDL_REG_MANIFEST_INVALID,
                    message: format!("manifest for '{model_id}' declares no .gguf file to load"),
                }),
            )
        })?;
    let locator = ModelLocator {
        registry_id: registered.model_id.clone(),
        file_path: services
            .models_root
            .join(&registered.model_id)
            .join(&gguf.relative_path),
        digest_sha256: gguf.sha256.clone(),
    };
    match services
        .supervisor
        .load_model(&admission.plan_id, &admission.plan_digest, &locator)
        .await
    {
        Ok(model_revision) => {
            services
                .audit
                .lock()
                .unwrap()
                .record(
                    "operator",
                    "admin.models.load",
                    &registered.model_id,
                    "ok",
                    None,
                    Some(&format!(
                        "plan {} revision {model_revision}",
                        admission.plan_id
                    )),
                )
                .map_err(|err| {
                    (
                        StatusCode::INTERNAL_SERVER_ERROR,
                        Json(ApiError {
                            code: err.code.get(),
                            message: format!(
                                "audit append failed; load result not recorded: {}",
                                err.message
                            ),
                        }),
                    )
                })?;
            Ok(Json(ModelLoadResponse {
                model_id: registered.model_id,
                model_revision,
            }))
        }
        Err(status) => {
            let _ = services.audit.lock().unwrap().record(
                "operator",
                "admin.models.load",
                &registered.model_id,
                "rejected",
                None,
                Some(&status.to_string()),
            );
            Err(engine_call_http_error(status))
        }
    }
}

/// POST /admin/v1/models/{model_id}/unload — issue the engine Unload
/// lifecycle command for the plan the applied admission carries. Same
/// RT-ADM-006 gate as load: without an applied admission there is no
/// plan-bound unload to issue, and the engine is left untouched.
async fn admin_models_unload(
    State(services): State<ModelRegistryState>,
    Path(model_id): Path<String>,
    headers: axum::http::HeaderMap,
    body: Option<Json<ConfirmRequest>>,
) -> Result<Json<serde_json::Value>, (StatusCode, Json<ApiError>)> {
    ensure_local_json_request(&headers)?;
    // Evicting the loaded model is destructive (RT-ADMGT-003): require the
    // explicit `confirm` body before any admission or engine interaction.
    if !body.is_some_and(|b| b.0.confirm) {
        let _ = services.audit.lock().unwrap().record(
            "operator",
            "admin.models.unload",
            &model_id,
            "rejected",
            None,
            Some("confirm=true required (OKK-ADM-0001)"),
        );
        return Err((
            StatusCode::BAD_REQUEST,
            Json(ApiError {
                code: codes::OKK_ADM_0001,
                message: "model unload requires confirm=true in the JSON body".to_string(),
            }),
        ));
    }
    let admission = match services
        .plans
        .lock()
        .unwrap()
        .get_applied()
        .map_err(plan_store_http_error)?
    {
        None => return Err(admission_gate_error(&model_id)),
        Some(admission) if !admission.model_id.eq_ignore_ascii_case(&model_id) => {
            return Err((
                StatusCode::CONFLICT,
                Json(ApiError {
                    code: codes::OKK_ADM_0007,
                    message: format!(
                        "applied admission plan '{}' targets model '{}', not '{model_id}'",
                        admission.plan_id, admission.model_id
                    ),
                }),
            ));
        }
        Some(admission) => admission,
    };
    let registered = {
        let registry = services.registry.lock().unwrap();
        registry
            .get(&model_id)
            .map_err(registry_http_error)?
            .ok_or_else(|| model_not_found(&model_id))?
    };
    match services.supervisor.unload_model(&admission.plan_id).await {
        Ok(()) => {
            services
                .audit
                .lock()
                .unwrap()
                .record(
                    "operator",
                    "admin.models.unload",
                    &registered.model_id,
                    "ok",
                    None,
                    Some(&format!("plan {}", admission.plan_id)),
                )
                .map_err(|err| {
                    (
                        StatusCode::INTERNAL_SERVER_ERROR,
                        Json(ApiError {
                            code: err.code.get(),
                            message: format!(
                                "audit append failed; unload result not recorded: {}",
                                err.message
                            ),
                        }),
                    )
                })?;
            Ok(Json(serde_json::json!({
                "status": "unloaded",
                "model_id": registered.model_id,
            })))
        }
        Err(status) => {
            let _ = services.audit.lock().unwrap().record(
                "operator",
                "admin.models.unload",
                &registered.model_id,
                "rejected",
                None,
                Some(&status.to_string()),
            );
            Err(engine_call_http_error(status))
        }
    }
}

/// POST /admin/v1/aliases/{alias} — switch what an alias resolves to
/// (design §5.2). The switch is atomic in the registry, audited, and
/// refuses unknown model IDs 404 `OKK-MDL-REG-NOT-FOUND`.
async fn admin_alias_switch(
    State(services): State<ModelRegistryState>,
    Path(alias): Path<String>,
    headers: axum::http::HeaderMap,
    body: Bytes,
) -> Result<Json<serde_json::Value>, (StatusCode, Json<ApiError>)> {
    ensure_local_json_request(&headers)?;
    let req: AliasSwitchBody = serde_json::from_slice(&body).map_err(|err| {
        (
            StatusCode::UNPROCESSABLE_ENTITY,
            Json(ApiError {
                code: codes::OKK_CPV_0001,
                message: format!("invalid request body: {err}"),
            }),
        )
    })?;
    if !req.confirm {
        let _ = services.audit.lock().unwrap().record(
            "operator",
            "admin.aliases.switch",
            &alias,
            "rejected",
            None,
            Some("confirm=true required (OKK-ADM-0001)"),
        );
        return Err((
            StatusCode::BAD_REQUEST,
            Json(ApiError {
                code: codes::OKK_ADM_0001,
                message: "alias switch requires confirm=true in the JSON body".to_string(),
            }),
        ));
    }
    {
        let registry = services.registry.lock().unwrap();
        registry.set_alias(&alias, &req.model_id).map_err(|err| {
            let _ = services.audit.lock().unwrap().record(
                "operator",
                "admin.aliases.switch",
                &alias,
                "rejected",
                None,
                Some(&err.to_string()),
            );
            registry_http_error(err)
        })?;
    }
    services
        .audit
        .lock()
        .unwrap()
        .record(
            "operator",
            "admin.aliases.switch",
            &alias,
            "ok",
            None,
            Some(&req.model_id),
        )
        .map_err(|err| {
            (
                StatusCode::INTERNAL_SERVER_ERROR,
                Json(ApiError {
                    code: err.code.get(),
                    message: format!(
                        "audit append failed; alias switch result not recorded: {}",
                        err.message
                    ),
                }),
            )
        })?;
    Ok(Json(serde_json::json!({
        "alias": alias,
        "model_id": req.model_id,
    })))
}

/// The model-registry management routes (RT-ADMGT-002, design §5.2). These
/// are nested at `/admin/v1/models` alongside the PRECHECK router: the
/// static PRECHECK paths win over the `/{model_id}` capture in matchit, and
/// the collection route `"/"` rewrites to the nest prefix itself.
fn models_admin_router(services: ModelRegistryState) -> Router {
    Router::new()
        .route("/", get(admin_models_list).post(admin_models_import))
        .route("/{model_id}", delete(admin_models_delete))
        .route("/{model_id}/status", get(admin_models_status))
        .route("/{model_id}/load", post(admin_models_load))
        .route("/{model_id}/unload", post(admin_models_unload))
        .layer(axum::extract::DefaultBodyLimit::max(
            MAX_ADM_APPLY_BODY_BYTES,
        ))
        .with_state(services)
}

/// The alias-switch route (design §5.2), nested at `/admin/v1/aliases`.
fn aliases_router(services: ModelRegistryState) -> Router {
    Router::new()
        .route("/{alias}", post(admin_alias_switch))
        .layer(axum::extract::DefaultBodyLimit::max(
            MAX_ADM_APPLY_BODY_BYTES,
        ))
        .with_state(services)
}

include!(concat!(env!("OUT_DIR"), "/console_generated.rs"));

/// GET / — the embedded console shell (PR-070). Served same-origin from
/// `web/console/dist/index.html`; the hashed JS/WASM assets are served
/// from `/<name>` by `console_asset`.
async fn console_index() -> Response {
    if CONSOLE_INDEX.is_empty() {
        return Response::builder()
            .header("content-type", "text/html; charset=utf-8")
            .body(Body::from(
                "okaki console not built — run `trunk build --release` in web/console",
            ))
            .unwrap();
    }
    Response::builder()
        .header("content-type", "text/html; charset=utf-8")
        .body(Body::from(CONSOLE_INDEX))
        .unwrap()
}

/// GET /<asset> — one embedded console asset (`.js` or `.wasm`).
async fn console_asset(Path(name): Path<String>) -> Response {
    if let Some(bytes) = console_asset_bytes(&name) {
        let content_type = if name.ends_with(".wasm") {
            "application/wasm"
        } else {
            "text/javascript"
        };
        return Response::builder()
            .header("content-type", content_type)
            .body(Body::from(bytes.to_vec()))
            .unwrap();
    }
    Response::builder()
        .status(StatusCode::NOT_FOUND)
        .body(Body::empty())
        .unwrap()
}

fn app_router(
    state: AppState,
    plan_history: Arc<Mutex<PlanHistoryStore>>,
    model_store: ModelStore,
    staging_area: Arc<Mutex<StagingArea>>,
    model_registry: ModelRegistry,
    models_root: PathBuf,
) -> Router {
    let admission = AdmissionState {
        store: plan_history.clone(),
        audit: state.audit.clone(),
    };
    let models = ModelSurfaceState {
        models: Arc::new(Mutex::new(model_store)),
        audit: state.audit.clone(),
    };
    let staging = StagingState {
        area: staging_area,
        audit: state.audit.clone(),
    };
    let models_admin = ModelRegistryState {
        registry: Arc::new(Mutex::new(model_registry)),
        models_root,
        plans: plan_history,
        audit: state.audit.clone(),
        supervisor: state.supervisor.clone(),
    };
    let router = Router::new()
        .route("/", get(console_index))
        .route("/healthz", get(healthz))
        .route("/readyz", get(readyz))
        .route("/admin/v1/version", get(version))
        .route("/admin/v1/health", get(admin_health))
        .route("/admin/v1/status", get(admin_status))
        .route("/metrics", get(metrics_handler))
        .route("/admin/v1/diag/export", get(diag_export))
        .route("/admin/v1/engine/reset", post(admin_engine_reset))
        .route("/admin/v1/profiles", get(admin_profiles))
        .route("/admin/v1/profiles/evaluate", post(admin_profiles_evaluate))
        .with_state(state)
        .nest("/admin/v1/admission", admission_router(admission))
        .nest("/admin/v1/models", model_router(models))
        .nest(
            "/admin/v1/models",
            models_admin_router(models_admin.clone()),
        )
        .nest("/admin/v1/aliases", aliases_router(models_admin))
        .nest("/admin/v1/staging", staging_router(staging));
    let mut router = router;
    // Embedded console assets (PR-070): build.rs extracted the hashed
    // asset names from the Trunk dist; one `/:asset` route serves them
    // all by segment name against the embedded asset table.
    // One route matching any single segment; console_asset dispatches
    // on the segment name against the embedded asset table.
    router = router.route("/{asset}", get(console_asset));
    router.layer(middleware::from_fn(correlation_id_middleware))
}

fn default_state_dir() -> PathBuf {
    // A missing or unusable home directory must not yield a relative state
    // path: `StagingArea::open` refuses relative roots fail-closed, which
    // would make the daemon unstartable merely because HOME is unset (for
    // example under a service account). Fall back to the working directory
    // as an absolute base.
    let home = std::env::var("HOME")
        .or_else(|_| std::env::var("USERPROFILE"))
        .ok()
        .filter(|home| !home.trim().is_empty() && PathBuf::from(home).is_absolute())
        .map(PathBuf::from)
        .unwrap_or_else(|| std::env::current_dir().unwrap_or_else(|_| PathBuf::from(".")));

    if cfg!(windows) {
        home.join("AppData").join("Local").join("Okaki")
    } else {
        home.join(".local").join("state").join("okaki")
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

    let metrics = Arc::new(MetricsRegistry::new());
    // Bridge supervisor status into the health/ready snapshots (1 s poll).
    let poll_status = status.clone();
    let poll_supervisor = supervisor.clone();
    let poll_metrics = metrics.clone();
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
                if let Some(snap) = &st.snapshot {
                    poll_metrics.snapshot_cache.put(EngineSnapshot {
                        gpu_util_pct: 0.0,
                        gpu_temp_c: snap.gpu_temperature_c as f64,
                        gpu_power_watts: snap.gpu_power_milliwatts as f64 / 1000.0,
                        vram_bytes: snap.vram_free_bytes,
                        ram_bytes: 0,
                        captured_at_ms: snap.snapshot_unix_ms,
                        active_model_alias: st.loaded_model.clone(),
                        active_model_revision: None,
                        ready: s.ready,
                    });
                }
            }
            tokio::time::sleep(Duration::from_millis(1000)).await;
        }
    });

    let state = AppState {
        _config: config.clone(),
        status,
        audit: audit_store,
        supervisor: supervisor.clone(),
        metrics,
    };

    // Gated-model acceptance store (PR-058): opened fail-closed next to the
    // audit store so the precheck surface never serves without its
    // verification source.
    let model_store = Arc::new(Mutex::new(ModelStore::open(
        &default_state_dir().join("model-store.db"),
    )?));
    let model_store = Arc::into_inner(model_store)
        .expect("the model store has no other owners at serve time")
        .into_inner()
        .expect("the model store lock is free at serve time");

    // Content-addressed staging area (design §8 step 3): opened before the
    // listener so a control plane that cannot maintain its staging area
    // fails closed rather than accepting downloads it cannot track.
    let staging_area = Arc::new(Mutex::new(
        StagingArea::open(default_state_dir().join("staging")).map_err(|e| {
            OkakiError::new(
                ErrorCode(codes::OKK_CPV_0001),
                format!("failed to open staging area: {e}"),
            )
        })?,
    ));

    // Model registry (PR-064, RT-MOD-011/RT-ADMGT-002): opened fail-closed
    // next to the audit store so the management surface never serves without
    // its registry; committed model bytes live under the sibling models root.
    let model_registry = ModelRegistry::open(default_state_dir().join("model-registry.db"))
        .map_err(|e| {
            let code = e.code();
            OkakiError::new(code, format!("failed to open model registry: {e}"))
        })?;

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
        app_router(
            state,
            plan_history,
            model_store,
            staging_area,
            model_registry,
            default_state_dir().join("models"),
        )
        .into_make_service(),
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
    use okaki_supervisor::{CachedSnapshot, CrashKind, SupervisorPhase};

    #[test]
    fn console_assets_embedded_when_dist_built() {
        // PR-070: with web/console/dist present (trunk build), the index
        // and every hashed asset are embedded; without dist they are empty
        // and okakid serves the build hint instead.
        if CONSOLE_INDEX.is_empty() {
            return;
        }
        assert!(CONSOLE_INDEX.contains("okaki console"));
        for name in CONSOLE_ASSET_NAMES {
            assert!(console_asset_bytes(name).is_some(), "asset {name}");
        }
    }

    #[test]
    fn engine_view_exposes_pb07_status_fields() {
        // Design §5.2 PB-07: VRAM holder, last-crash code, explicit
        // quarantine flag, and snapshot freshness are first-class fields.
        let json = serde_json::to_value(EngineView {
            phase: "idle".to_string(),
            pid: None,
            port: None,
            restart_count: 2,
            ready: false,
            vram_holder: Some("org/model@rev".to_string()),
            last_crash: Some(CrashView {
                kind: "hang".to_string(),
                code: CrashKind::Hang.code(),
                exit_code: Some(3),
                unix_ms: 42,
            }),
            quarantined: true,
            quarantine_reason: Some("restart budget exhausted".to_string()),
            last_error_code: Some(CrashKind::Hang.code()),
            snapshot_age_ms: Some(1_500),
            snapshot_fresh: false,
        })
        .expect("serialize");
        assert_eq!(json["vram_holder"], "org/model@rev");
        assert_eq!(json["last_crash"]["code"], "OKK-ENG-HANG");
        assert_eq!(json["quarantined"], true);
        assert_eq!(json["snapshot_age_ms"], 1_500);
        assert_eq!(json["snapshot_fresh"], false);
    }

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
                gpu_temperature_c: 0,
                gpu_power_milliwatts: 0,
                vram_free_bytes: 0,
            }),
            loaded_model: None,
        }
    }

    #[test]
    fn bounded_digest_text_keeps_only_exact_hex() {
        let hex = "a".repeat(64);
        assert_eq!(bounded_digest_text(&hex), hex);
        // Oversized, short, uppercase, and non-hex payloads are withheld so
        // rejected apply requests cannot grow the audit table (SEC finding on
        // PR-033).
        assert_eq!(
            bounded_digest_text(&"a".repeat(65)),
            "<digest withheld: non-hex or oversized>"
        );
        assert_eq!(
            bounded_digest_text(&"a".repeat(63)),
            "<digest withheld: non-hex or oversized>"
        );
        assert_eq!(
            bounded_digest_text(&"A".repeat(64)),
            "<digest withheld: non-hex or oversized>"
        );
        assert_eq!(
            bounded_digest_text("not a digest at all"),
            "<digest withheld: non-hex or oversized>"
        );
    }

    #[test]
    fn parse_apply_body_bounds_and_validates() {
        // Oversized bodies are rejected before deserialization.
        let huge = vec![b'x'; MAX_ADM_APPLY_BODY_BYTES + 1];
        assert!(parse_apply_body(&huge).is_err());
        // A well-formed apply body parses.
        let good = serde_json::json!({
            "plan_id": "11111111-1111-4111-8111-111111111111",
            "plan_digest": "a".repeat(64),
            "request": dry_run_body(),
        });
        assert!(parse_apply_body(good.to_string().as_bytes()).is_ok());
        // Unknown top-level fields fail closed (deny_unknown_fields).
        let mut extra = good.as_object().unwrap().clone();
        extra.insert("bogus".into(), serde_json::json!(1));
        let extra_bytes = serde_json::to_vec(&extra).unwrap();
        assert!(parse_apply_body(&extra_bytes).is_err());
        // Unknown nested fields also fail closed.
        let mut nested = good.as_object().unwrap().clone();
        let mut req = nested["request"].as_object().unwrap().clone();
        req.insert("bogus".into(), serde_json::json!(1));
        nested.insert("request".into(), serde_json::Value::Object(req));
        let nested_bytes = serde_json::to_vec(&nested).unwrap();
        assert!(parse_apply_body(&nested_bytes).is_err());
    }

    #[test]
    fn bounded_plan_id_text_keeps_only_uuids() {
        let id = uuid::Uuid::new_v4().to_string();
        assert_eq!(bounded_plan_id_text(&id), id);
        assert_eq!(
            bounded_plan_id_text(&"x".repeat(512)),
            "<plan_id withheld: not a uuid>"
        );
        assert_eq!(
            bounded_plan_id_text("not-a-uuid"),
            "<plan_id withheld: not a uuid>"
        );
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
    /// in-memory plan-history store and audit store, for full-URI tests
    /// (PR-032).
    fn admission_test_router(store: Arc<Mutex<PlanHistoryStore>>) -> Router {
        let audit = Arc::new(Mutex::new(
            AuditStore::open(&PathBuf::from(":memory:")).expect("in-memory audit store"),
        ));
        Router::new().nest(
            "/admin/v1/admission",
            admission_router(AdmissionState { store, audit }),
        )
    }

    /// Staging router nested at its production prefix over a throwaway
    /// staging root, for full-URI tests (PR-059).
    fn staging_test_router() -> (Router, okaki_staging::StagingArea, PathBuf) {
        let (router, area, root, _) = staging_test_router_with_audit();
        (router, area, root)
    }

    /// Same router, but hands back the audit store so tests can assert that
    /// every outcome — including parse failures — left an audit entry.
    fn staging_test_router_with_audit() -> (
        Router,
        okaki_staging::StagingArea,
        PathBuf,
        Arc<Mutex<AuditStore>>,
    ) {
        let root = std::env::temp_dir().join(format!("okakid-staging-test-{}", Uuid::new_v4()));
        let area = okaki_staging::StagingArea::open(root.clone()).expect("open staging area");
        let audit = Arc::new(Mutex::new(
            AuditStore::open(&PathBuf::from(":memory:")).expect("in-memory audit store"),
        ));
        let router = Router::new().nest(
            "/admin/v1/staging",
            staging_router(StagingState {
                area: Arc::new(Mutex::new(area.clone())),
                audit: audit.clone(),
            }),
        );
        (router, area, root, audit)
    }

    async fn delete_json(
        router: Router,
        uri: &str,
        body: Option<serde_json::Value>,
    ) -> (StatusCode, serde_json::Value) {
        let mut builder = axum::http::Request::delete(uri);
        if let Some(body) = body {
            builder = builder.header(axum::http::header::CONTENT_TYPE, "application/json");
            let response = router
                .oneshot(
                    builder
                        .body(axum::body::Body::from(body.to_string()))
                        .unwrap(),
                )
                .await
                .unwrap();
            return finish_json(response).await;
        }
        let response = router
            .oneshot(builder.body(axum::body::Body::empty()).unwrap())
            .await
            .unwrap();
        finish_json(response).await
    }

    async fn finish_json(
        response: axum::http::Response<axum::body::Body>,
    ) -> (StatusCode, serde_json::Value) {
        let status = response.status();
        let bytes = axum::body::to_bytes(response.into_body(), 1 << 20)
            .await
            .unwrap();
        let payload: serde_json::Value = serde_json::from_slice(&bytes).unwrap_or_default();
        (status, payload)
    }

    /// A deterministic 64-character lowercase-hex identifier.
    fn fake_digest(seed: u8) -> String {
        std::iter::repeat_n(format!("{seed:02x}"), 32).collect()
    }

    #[tokio::test]
    async fn staging_list_starts_empty() {
        let (router, _area, root) = staging_test_router();
        let (status, payload) = get_json(router, "/admin/v1/staging").await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(payload["entries"], serde_json::json!([]));
        let _ = std::fs::remove_dir_all(root);
    }

    #[tokio::test]
    async fn staging_list_discovers_staged_entry() {
        let (router, area, root) = staging_test_router();
        let id = fake_digest(0xab);
        let mut download = area.begin(&id, 8).expect("begin");
        download
            .record_verified_chunk(0, b"staged!!")
            .expect("record chunk");

        let (status, payload) = get_json(router, "/admin/v1/staging").await;
        assert_eq!(status, StatusCode::OK);
        let entries = payload["entries"].as_array().expect("entries array");
        assert_eq!(entries.len(), 1);
        assert_eq!(entries[0]["id"], id);
        assert_eq!(entries[0]["state"], "resumable");
        assert_eq!(entries[0]["verified_bytes"], 8);
        assert_eq!(entries[0]["expected_total_bytes"], 8);
        assert_eq!(entries[0]["stale"], false);
        let _ = std::fs::remove_dir_all(root);
    }

    #[tokio::test]
    async fn staging_remove_requires_confirm() {
        let (router, area, root) = staging_test_router();
        let id = fake_digest(0x11);
        area.begin(&id, 4).expect("begin");
        // No body at all, and a body without confirm, are both rejections.
        let (status, payload) =
            delete_json(router.clone(), &format!("/admin/v1/staging/{id}"), None).await;
        assert_eq!(status, StatusCode::BAD_REQUEST);
        assert_eq!(payload["code"], "OKK-ADM-0001");
        // An object without the required `confirm` key is a parse failure
        // under the required-field schema: the malformed-request rejection,
        // audited like any other refusal.
        let (status, payload) = delete_json(
            router.clone(),
            &format!("/admin/v1/staging/{id}"),
            Some(serde_json::json!({})),
        )
        .await;
        assert_eq!(status, StatusCode::BAD_REQUEST);
        assert_eq!(payload["code"], "OKK-MDL-STAGING-REQUEST-MALFORMED");
        // The rejection never touched disk.
        assert!(root.join(&id[..2]).join(&id).exists());
        let _ = std::fs::remove_dir_all(root);
    }

    #[tokio::test]
    async fn staging_remove_reclaims_bytes() {
        let (router, area, root) = staging_test_router();
        let id = fake_digest(0x22);
        let mut download = area.begin(&id, 6).expect("begin");
        download
            .record_verified_chunk(0, b"hello!")
            .expect("record");

        let (status, payload) = delete_json(
            router,
            &format!("/admin/v1/staging/{id}"),
            Some(serde_json::json!({ "confirm": true })),
        )
        .await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(payload["status"], "removed");
        assert_eq!(payload["bytes_reclaimed"], 6);
        assert!(!root.join(&id[..2]).join(&id).exists());
        let _ = std::fs::remove_dir_all(root);
    }

    #[tokio::test]
    async fn staging_remove_absent_is_404() {
        let (router, _area, root) = staging_test_router();
        let (status, payload) = delete_json(
            router,
            &format!("/admin/v1/staging/{}", fake_digest(0x33)),
            Some(serde_json::json!({ "confirm": true })),
        )
        .await;
        assert_eq!(status, StatusCode::NOT_FOUND);
        assert_eq!(payload["code"], "OKK-MDL-STAGING-ABSENT");
        let _ = std::fs::remove_dir_all(root);
    }

    #[tokio::test]
    async fn staging_remove_malformed_id_is_422_and_never_touches_disk() {
        let (router, _area, root) = staging_test_router();
        // A traversal attempt is an id-shape failure, not a filesystem op
        // (design §9, SEC-007).
        let (status, payload) = delete_json(
            router.clone(),
            "/admin/v1/staging/..%2f..%2fsecrets",
            Some(serde_json::json!({ "confirm": true })),
        )
        .await;
        assert_eq!(status, StatusCode::UNPROCESSABLE_ENTITY);
        assert_eq!(payload["code"], "OKK-MDL-STAGING-ID-INVALID");
        let (status, payload) = delete_json(
            router,
            &format!("/admin/v1/staging/{}", fake_digest(0x44)),
            None,
        )
        .await;
        // Confirm gate still precedes id validation, so the response is the
        // confirmation rejection.
        assert_eq!(status, StatusCode::BAD_REQUEST);
        assert_eq!(payload["code"], "OKK-ADM-0001");
        let _ = std::fs::remove_dir_all(root);
    }

    #[tokio::test]
    async fn staging_remove_never_accepts_unnamed_confirmations() {
        let (router, area, root) = staging_test_router();
        let id = fake_digest(0x66);
        area.begin(&id, 4).expect("begin");
        // Only the object form with the named boolean `confirm: true` may
        // succeed; every other shape or value is a malformed-request
        // rejection, and nothing may remove the entry.
        for (raw, expected) in [
            ("[true]", "OKK-MDL-STAGING-REQUEST-MALFORMED"),
            ("true", "OKK-MDL-STAGING-REQUEST-MALFORMED"),
            ("{}", "OKK-MDL-STAGING-REQUEST-MALFORMED"),
            ("{\"confirmed\": true}", "OKK-MDL-STAGING-REQUEST-MALFORMED"),
            ("{\"confirm\": false}", "OKK-ADM-0001"),
            (
                "{\"confirm\": \"true\"}",
                "OKK-MDL-STAGING-REQUEST-MALFORMED",
            ),
            ("{\"confirm\": 1}", "OKK-MDL-STAGING-REQUEST-MALFORMED"),
        ] {
            let response = axum::http::Request::delete(format!("/admin/v1/staging/{id}"))
                .header(axum::http::header::CONTENT_TYPE, "application/json")
                .body(axum::body::Body::from(raw))
                .unwrap();
            let (status, payload) =
                finish_json(router.clone().oneshot(response).await.unwrap()).await;
            assert_eq!(status, StatusCode::BAD_REQUEST, "body {raw}");
            assert_eq!(payload["code"], expected, "body {raw}");
            assert!(root.join(&id[..2]).join(&id).exists());
            assert_eq!(area.list(now_unix_ms()).expect("list").len(), 1);
        }
        let _ = std::fs::remove_dir_all(root);
    }

    #[tokio::test]
    async fn staging_remove_malformed_body_is_audited_rejection() {
        let (router, area, root, audit) = staging_test_router_with_audit();
        let id = fake_digest(0x55);
        area.begin(&id, 4).expect("begin");
        // A body that does not parse is a rejection like any other: audited,
        // and never allowed to bypass the confirm gate silently.
        let response = axum::http::Request::delete(format!("/admin/v1/staging/{id}"))
            .body(axum::body::Body::from("{not json"))
            .unwrap();
        let (status, payload) = finish_json(router.oneshot(response).await.unwrap()).await;
        assert_eq!(status, StatusCode::BAD_REQUEST);
        assert_eq!(payload["code"], "OKK-MDL-STAGING-REQUEST-MALFORMED");
        let rejections: i64 = audit
            .lock()
            .unwrap()
            .connection
            .query_row(
                "SELECT COUNT(*) FROM audit WHERE result = 'rejected'",
                params![],
                |row| row.get(0),
            )
            .unwrap();
        assert_eq!(rejections, 1);
        assert!(root.join(&id[..2]).join(&id).exists());
        let _ = std::fs::remove_dir_all(root);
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

    // --- PR-033: apply (RT-ADM-004..007, design §6.2) -------------------

    fn apply_body(
        plan_id: &str,
        request: serde_json::Value,
        plan_digest: serde_json::Value,
    ) -> serde_json::Value {
        serde_json::json!({
            "plan_id": plan_id,
            "plan_digest": plan_digest,
            "request": request,
        })
    }

    /// One revalidation input whose change must flip the recorded digest.
    struct DigestInputCase {
        field: &'static str,
        mutate: fn(&mut serde_json::Value),
    }

    /// Records a plan through the dry-run endpoint on the same router and
    /// returns the persisted plan payload.
    async fn record_plan_on(router: &Router, body: serde_json::Value) -> serde_json::Value {
        let response = router
            .clone()
            .oneshot(
                axum::http::Request::post("/admin/v1/admission/dry-run")
                    .header(axum::http::header::CONTENT_TYPE, "application/json")
                    .body(axum::body::Body::from(body.to_string()))
                    .unwrap(),
            )
            .await
            .unwrap();
        assert_eq!(response.status(), StatusCode::OK);
        let bytes = axum::body::to_bytes(response.into_body(), 1 << 20)
            .await
            .unwrap();
        serde_json::from_slice(&bytes).unwrap()
    }

    async fn post_apply(
        router: Router,
        body: serde_json::Value,
    ) -> (StatusCode, serde_json::Value) {
        let response = router
            .oneshot(
                axum::http::Request::post("/admin/v1/admission/apply")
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
        let value = serde_json::from_slice(&bytes).unwrap();
        (status, value)
    }

    #[tokio::test]
    async fn apply_records_the_load_gate_when_revalidation_matches() {
        // RT-ADM-004/006: an apply whose observed inputs reproduce the
        // recorded digest records the durable admission gate.
        let store = Arc::new(Mutex::new(PlanHistoryStore::open_in_memory()));
        let router = admission_test_router(store.clone());
        let plan = record_plan_on(&router, dry_run_body()).await;
        let plan_id = plan["plan_id"].as_str().expect("plan_id").to_string();

        let (status, applied) = post_apply(
            router.clone(),
            apply_body(&plan_id, dry_run_body(), plan["plan_digest"].clone()),
        )
        .await;
        assert_eq!(status, StatusCode::OK);
        assert!(
            applied["invalidated_plan_id"].is_null(),
            "first apply supersedes nothing"
        );
        assert_eq!(applied["plan"]["plan_digest"], plan["plan_digest"]);
        // The nested plan carries the recorded identity, which resolves in
        // the plan history (PR review: the re-evaluation's fresh UUID must
        // not leak into the apply response).
        assert_eq!(applied["plan"]["plan_id"], plan_id);
        assert_eq!(applied["plan"]["created_at"], plan["created_at"]);
        assert!(!applied["applied_at"]
            .as_str()
            .expect("applied_at")
            .is_empty());

        // The gate read surface reports the recorded admission.
        let (status, gate) = get_json(router, "/admin/v1/admission/applied").await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(gate["plan_id"], plan_id);
        assert_eq!(gate["model_id"], "test-model");
        assert_eq!(gate["backend"], "cuda-cublaslt");

        // The load gate authorises the recorded model only (RT-ADM-006).
        assert!(authorise_model_load(&store.lock().unwrap(), "test-model").is_ok());
        let err = authorise_model_load(&store.lock().unwrap(), "other-model").unwrap_err();
        assert_eq!(err.code.0, "OKK-ADM-0007");
    }

    #[tokio::test]
    async fn apply_fails_closed_on_unknown_plan_or_bad_body() {
        let router =
            admission_test_router(Arc::new(Mutex::new(PlanHistoryStore::open_in_memory())));
        // No admission applied yet: the gate read is a 404.
        let (status, payload) = get_json(router.clone(), "/admin/v1/admission/applied").await;
        assert_eq!(status, StatusCode::NOT_FOUND);
        assert_eq!(payload["code"], "OKK-ADM-0004");

        let (status, payload) = post_apply(
            router.clone(),
            apply_body(
                "no-such-plan",
                dry_run_body(),
                serde_json::json!("d".repeat(64)),
            ),
        )
        .await;
        assert_eq!(status, StatusCode::NOT_FOUND);
        assert_eq!(payload["code"], "OKK-ADM-0004");

        let (status, payload) = post_apply(router, serde_json::json!({ "plan_id": 5 })).await;
        assert_eq!(status, StatusCode::UNPROCESSABLE_ENTITY);
        assert_eq!(payload["code"], "OKK-ADM-0002");
    }

    #[tokio::test]
    async fn apply_rejects_digest_mismatch_for_every_changed_digest_input() {
        // RT-ADM-005: any change to a plan-identity input must reject the
        // apply with OKK-ADM-0006 — the invalidation matrix, digest-surface.
        let cases = vec![
            DigestInputCase {
                field: "slots",
                mutate: |b| b["slots"] = serde_json::json!(3),
            },
            DigestInputCase {
                field: "context_limit_tokens",
                mutate: |b| b["context_limit_tokens"] = serde_json::json!(8192),
            },
            DigestInputCase {
                field: "model_revision",
                mutate: |b| b["model_revision"] = serde_json::json!("rev-0002"),
            },
            DigestInputCase {
                field: "driver_version",
                mutate: |b| b["driver_version"] = serde_json::json!("561.00"),
            },
            DigestInputCase {
                field: "capability_matrix_revision",
                mutate: |b| b["capability_matrix_revision"] = serde_json::json!("cm-2026.02"),
            },
            DigestInputCase {
                field: "total_memory_bytes",
                mutate: |b| b["total_memory_bytes"] = serde_json::json!(21474836480u64),
            },
        ];
        for case in cases {
            let router =
                admission_test_router(Arc::new(Mutex::new(PlanHistoryStore::open_in_memory())));
            let plan = record_plan_on(&router, dry_run_body()).await;
            let plan_id = plan["plan_id"].as_str().expect("plan_id").to_string();
            let mut request = dry_run_body();
            (case.mutate)(&mut request);
            let (status, payload) = post_apply(
                router.clone(),
                apply_body(&plan_id, request, plan["plan_digest"].clone()),
            )
            .await;
            let field = case.field;
            assert_eq!(status, StatusCode::CONFLICT, "field {field} must reject");
            assert_eq!(payload["code"], "OKK-ADM-0006", "field {field} code");
            // The gate is untouched: a rejected apply never becomes applied.
            let (status, _) = get_json(router, "/admin/v1/admission/applied").await;
            assert_eq!(status, StatusCode::NOT_FOUND, "field {field} left no gate");
        }
    }

    #[tokio::test]
    async fn apply_rejects_model_mismatch_against_the_recorded_plan() {
        let router =
            admission_test_router(Arc::new(Mutex::new(PlanHistoryStore::open_in_memory())));
        let plan = record_plan_on(&router, dry_run_body()).await;
        let plan_id = plan["plan_id"].as_str().expect("plan_id").to_string();
        // model_id is informational (not a digest input), so the recorded
        // plan digest still matches; the recorded model check must fire.
        let mut request = dry_run_body();
        request["model_id"] = serde_json::json!("other-model");
        let (status, payload) = post_apply(
            router,
            apply_body(&plan_id, request, plan["plan_digest"].clone()),
        )
        .await;
        assert_eq!(status, StatusCode::CONFLICT);
        assert_eq!(payload["code"], "OKK-ADM-0005");
    }

    #[tokio::test]
    async fn apply_rejects_a_plan_that_is_no_longer_runnable() {
        // RT-ADM-004: a recorded plan that re-evaluates to NOT_RUNNABLE is
        // rejected even when the digest matches.
        let router =
            admission_test_router(Arc::new(Mutex::new(PlanHistoryStore::open_in_memory())));
        let body = not_runnable_dry_run_body();
        let plan = record_plan_on(&router, body.clone()).await;
        assert_eq!(plan["execution_class"], "NOT_RUNNABLE");
        let plan_id = plan["plan_id"].as_str().expect("plan_id").to_string();
        let (status, payload) = post_apply(
            router,
            apply_body(&plan_id, body, plan["plan_digest"].clone()),
        )
        .await;
        assert_eq!(status, StatusCode::CONFLICT);
        assert_eq!(payload["code"], "OKK-ADM-0005");
    }

    #[tokio::test]
    async fn apply_rejects_placement_change_under_identical_digest() {
        // RT-ADM-007: manual_gpu_layers is not a digest input, so an
        // offload-count change keeps the digest identical while moving the
        // placement; the apply must still reject the stale plan.
        let router =
            admission_test_router(Arc::new(Mutex::new(PlanHistoryStore::open_in_memory())));
        let mut manual = dry_run_body();
        manual["runtime_profile"] = serde_json::json!("MANUAL");
        manual["manual_gpu_layers"] = serde_json::json!(32);
        let plan = record_plan_on(&router, manual.clone()).await;
        let plan_id = plan["plan_id"].as_str().expect("plan_id").to_string();
        assert_eq!(plan["gpu_layers"], 32);

        let mut changed = manual;
        changed["manual_gpu_layers"] = serde_json::json!(16);
        let (status, payload) = post_apply(
            router,
            apply_body(&plan_id, changed, plan["plan_digest"].clone()),
        )
        .await;
        assert_eq!(status, StatusCode::CONFLICT);
        assert_eq!(payload["code"], "OKK-ADM-0005");
    }

    #[tokio::test]
    async fn apply_supersedes_the_previous_admission() {
        let store = Arc::new(Mutex::new(PlanHistoryStore::open_in_memory()));
        let router = admission_test_router(store.clone());
        let first = record_plan_on(&router, dry_run_body()).await;
        let first_id = first["plan_id"].as_str().expect("plan_id").to_string();
        let mut second_request = dry_run_body();
        second_request["slots"] = serde_json::json!(1);
        let second = record_plan_on(&router, second_request.clone()).await;
        let second_id = second["plan_id"].as_str().expect("plan_id").to_string();
        assert_ne!(first_id, second_id);

        let (status, _) = post_apply(
            router.clone(),
            apply_body(&first_id, dry_run_body(), first["plan_digest"].clone()),
        )
        .await;
        assert_eq!(status, StatusCode::OK);
        let (status, superseded) = post_apply(
            router.clone(),
            apply_body(&second_id, second_request, second["plan_digest"].clone()),
        )
        .await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(
            superseded["invalidated_plan_id"]
                .as_str()
                .expect("invalidated"),
            first_id,
            "a new apply supersedes the previous admission (RT-ADM-007)"
        );
        let (status, gate) = get_json(router, "/admin/v1/admission/applied").await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(gate["plan_id"], second_id);
    }

    #[tokio::test]
    async fn revalidation_failure_invalidates_the_applied_gate() {
        // RT-ADM-007 core: a failed revalidation of the currently applied
        // plan clears the load gate; a failed revalidation of a superseded
        // plan does not.
        let store = Arc::new(Mutex::new(PlanHistoryStore::open_in_memory()));
        let router = admission_test_router(store.clone());
        let first = record_plan_on(&router, dry_run_body()).await;
        let first_id = first["plan_id"].as_str().expect("plan_id").to_string();
        let mut second_request = dry_run_body();
        second_request["slots"] = serde_json::json!(1);
        let second = record_plan_on(&router, second_request.clone()).await;
        let second_id = second["plan_id"].as_str().expect("plan_id").to_string();

        post_apply(
            router.clone(),
            apply_body(&first_id, dry_run_body(), first["plan_digest"].clone()),
        )
        .await;
        post_apply(
            router.clone(),
            apply_body(
                &second_id,
                second_request.clone(),
                second["plan_digest"].clone(),
            ),
        )
        .await;

        // The applied plan fails revalidation: its gate row must disappear.
        let mut stale = dry_run_body();
        stale["slots"] = serde_json::json!(3);
        let (status, payload) = post_apply(
            router.clone(),
            apply_body(&first_id, stale.clone(), first["plan_digest"].clone()),
        )
        .await;
        assert_eq!(status, StatusCode::CONFLICT);
        assert_eq!(payload["code"], "OKK-ADM-0006");
        let (status, gate) = get_json(router.clone(), "/admin/v1/admission/applied").await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(
            gate["plan_id"], second_id,
            "invalidating a superseded plan must not clear the applied gate"
        );

        // Now invalidate the applied plan itself.
        let mut stale_applied = second_request;
        stale_applied["kv_format"] = serde_json::json!("q4_0");
        let (status, payload) = post_apply(
            router.clone(),
            apply_body(&second_id, stale_applied, second["plan_digest"].clone()),
        )
        .await;
        assert_eq!(status, StatusCode::CONFLICT);
        assert_eq!(payload["code"], "OKK-ADM-0006");
        let (status, payload) = get_json(router, "/admin/v1/admission/applied").await;
        assert_eq!(status, StatusCode::NOT_FOUND);
        assert_eq!(payload["code"], "OKK-ADM-0004");
        let err = authorise_model_load(&store.lock().unwrap(), "test-model").unwrap_err();
        assert_eq!(err.code.0, "OKK-ADM-0007");
    }

    #[tokio::test]
    async fn apply_persistence_failure_is_fail_closed() {
        let store = Arc::new(Mutex::new(PlanHistoryStore::open_in_memory()));
        let router = admission_test_router(store.clone());
        let plan = record_plan_on(&router, dry_run_body()).await;
        let plan_id = plan["plan_id"].as_str().expect("plan_id").to_string();
        {
            store
                .lock()
                .unwrap()
                .connection()
                .execute_batch("DROP TABLE applied_admissions;")
                .expect("drop applied_admissions table");
        }
        let (status, payload) = post_apply(
            router,
            apply_body(&plan_id, dry_run_body(), plan["plan_digest"].clone()),
        )
        .await;
        assert_eq!(status, StatusCode::INTERNAL_SERVER_ERROR);
        assert_eq!(payload["code"], "OKK-ADM-0003");
    }

    #[tokio::test]
    async fn apply_rejects_a_cited_digest_that_does_not_match_the_recorded_plan() {
        // Design §6.2: apply is confirmed by plan id *and* the digest the
        // caller observed. A stale caller citation is rejected before any
        // re-evaluation, and it must not disturb a valid applied gate.
        let router =
            admission_test_router(Arc::new(Mutex::new(PlanHistoryStore::open_in_memory())));
        let plan = record_plan_on(&router, dry_run_body()).await;
        let plan_id = plan["plan_id"].as_str().expect("plan_id").to_string();
        let (status, _) = post_apply(
            router.clone(),
            apply_body(&plan_id, dry_run_body(), plan["plan_digest"].clone()),
        )
        .await;
        assert_eq!(status, StatusCode::OK);

        let (status, payload) = post_apply(
            router.clone(),
            apply_body(&plan_id, dry_run_body(), serde_json::json!("f".repeat(64))),
        )
        .await;
        assert_eq!(status, StatusCode::CONFLICT);
        assert_eq!(payload["code"], "OKK-ADM-0006");
        // The recorded plan is unchanged, so the applied gate stands.
        let (status, gate) = get_json(router, "/admin/v1/admission/applied").await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(gate["plan_id"], plan_id);
    }

    #[tokio::test]
    async fn planner_rejection_invalidates_the_applied_gate() {
        // PR review: a planner rejection during revalidation is a failed
        // revalidation too — it must clear the gate of the plan it targets
        // (RT-ADM-007), not leave a stale applied admission behind.
        let router =
            admission_test_router(Arc::new(Mutex::new(PlanHistoryStore::open_in_memory())));
        let plan = record_plan_on(&router, dry_run_body()).await;
        let plan_id = plan["plan_id"].as_str().expect("plan_id").to_string();
        let (status, _) = post_apply(
            router.clone(),
            apply_body(&plan_id, dry_run_body(), plan["plan_digest"].clone()),
        )
        .await;
        assert_eq!(status, StatusCode::OK);

        // Same plan id and recorded digest, but observed inputs the planner
        // itself rejects.
        let mut request = dry_run_body();
        request["runtime_profile"] = serde_json::json!("NOT-A-PROFILE");
        let (status, payload) = post_apply(
            router.clone(),
            apply_body(&plan_id, request, plan["plan_digest"].clone()),
        )
        .await;
        assert_eq!(status, StatusCode::UNPROCESSABLE_ENTITY);
        assert_eq!(payload["code"], "OKK-ADM-0002");
        let (status, payload) = get_json(router, "/admin/v1/admission/applied").await;
        assert_eq!(status, StatusCode::NOT_FOUND);
        assert_eq!(payload["code"], "OKK-ADM-0004");
    }

    // --- PR-058: model PRECHECK + gated acceptance surface ---

    /// Model surface nested at its production prefix, with fresh in-memory
    /// model store and audit store, for full-URI tests (PR-058).
    fn model_test_router() -> (Router, Arc<Mutex<AuditStore>>, Arc<Mutex<ModelStore>>) {
        let audit = Arc::new(Mutex::new(
            AuditStore::open(&PathBuf::from(":memory:")).expect("in-memory audit store"),
        ));
        let models = Arc::new(Mutex::new(
            ModelStore::open(&PathBuf::from(":memory:")).expect("in-memory model store"),
        ));
        let router = Router::new().nest(
            "/admin/v1/models",
            model_router(ModelSurfaceState {
                models: models.clone(),
                audit: audit.clone(),
            }),
        );
        (router, audit, models)
    }

    fn precheck_body() -> serde_json::Value {
        serde_json::json!({
            "source_ref": "hf:owner/model@main",
            "expected_size_bytes": 12_000_000_000u64,
            "free_capacity_bytes": 24_000_000_000u64,
            "declared_format": "gguf",
            "declared_license": "mit",
            "gated": false
        })
    }

    async fn post_models(
        router: Router,
        route: &str,
        body: serde_json::Value,
    ) -> (StatusCode, serde_json::Value) {
        let response = router
            .oneshot(
                axum::http::Request::post(route)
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
        let value = serde_json::from_slice(&bytes).unwrap();
        (status, value)
    }

    fn audit_operations(audit: &Arc<Mutex<AuditStore>>) -> Vec<(String, String)> {
        let store = audit.lock().unwrap();
        let mut stmt = store
            .connection
            .prepare("SELECT operation, result FROM audit ORDER BY seq")
            .unwrap();
        stmt.query_map([], |row| {
            Ok((row.get::<_, String>(0)?, row.get::<_, String>(1)?))
        })
        .unwrap()
        .map(Result::unwrap)
        .collect()
    }

    // --- PR-064: model registry management surface (RT-ADMGT-002) ---

    struct RegistryEnv {
        router: Router,
        admin_state: ModelRegistryState,
        audit: Arc<Mutex<AuditStore>>,
        registry: Arc<Mutex<ModelRegistry>>,
        plans: Arc<Mutex<PlanHistoryStore>>,
        models_root: PathBuf,
    }

    impl RegistryEnv {
        fn cleanup(self) {
            let _ = std::fs::remove_dir_all(&self.models_root);
        }
    }

    async fn registry_env() -> RegistryEnv {
        let audit = Arc::new(Mutex::new(
            AuditStore::open(&PathBuf::from(":memory:")).expect("in-memory audit store"),
        ));
        let registry = Arc::new(Mutex::new(ModelRegistry::open_in_memory()));
        let plans = Arc::new(Mutex::new(
            PlanHistoryStore::open(&PathBuf::from(":memory:")).expect("in-memory plan history"),
        ));
        let models_root =
            std::env::temp_dir().join(format!("okakid-models-admin-{}", Uuid::new_v4()));
        // The supervisor is real but its engine binary never exists: every
        // lifecycle call fails closed, which is exactly the surface under
        // test here (gates and fail-closed engine errors).
        let supervisor = Supervisor::start(
            SupervisorConfig {
                binary_path: models_root.join("no-such-engine"),
                matrix_path: models_root.join("no-such-matrix.yaml"),
                lease_path: models_root.join("engine.lease"),
                ..SupervisorConfig::default()
            },
            Arc::new(DaemonAuditSink {
                store: audit.clone(),
            }),
        )
        .await;
        let admin_state = ModelRegistryState {
            registry: registry.clone(),
            models_root: models_root.clone(),
            plans: plans.clone(),
            audit: audit.clone(),
            supervisor,
        };
        let router = Router::new()
            .nest("/admin/v1/models", models_admin_router(admin_state.clone()))
            .nest("/admin/v1/aliases", aliases_router(admin_state.clone()));
        RegistryEnv {
            router,
            admin_state,
            audit,
            registry,
            plans,
            models_root,
        }
    }

    /// Stages a fake GGUF file with a real SHA-256 and builds the matching
    /// READY manifest, so `register()`'s verification path runs for real.
    fn staged_model_dir(root: &std::path::Path, model_id: &str) -> (PathBuf, ReadyManifest) {
        let staged_dir = root.join("staged").join(model_id);
        std::fs::create_dir_all(&staged_dir).unwrap();
        let bytes = b"fake gguf payload for okakid registry tests".to_vec();
        std::fs::write(staged_dir.join("model.gguf"), &bytes).unwrap();
        let digest = format!("{:x}", Sha256::digest(&bytes));
        let manifest = ReadyManifest {
            model_id: model_id.to_string(),
            source_url: "file:///models/test-model.gguf".to_string(),
            immutable_revision: "rev-1".to_string(),
            files: vec![okaki_registration::ManifestFile {
                relative_path: "model.gguf".to_string(),
                sha256: digest,
                bytes: bytes.len() as u64,
            }],
            format: "gguf".to_string(),
            quantization: Some("Q4_K_M".to_string()),
            tokenizer_identity: "sha256:tokenizer-identity".to_string(),
            chat_template_identity: "sha256:template-identity".to_string(),
            license_metadata: "mit".to_string(),
            acquired_at_unix_ms: 1_700_000_000_000,
            tool_version: "okaki-test".to_string(),
        };
        (staged_dir, manifest)
    }

    async fn json_request(
        method: axum::http::Method,
        router: Router,
        uri: &str,
        body: serde_json::Value,
    ) -> (StatusCode, serde_json::Value) {
        let response = router
            .oneshot(
                axum::http::Request::builder()
                    .method(method)
                    .uri(uri)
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
        (status, serde_json::from_slice(&bytes).unwrap_or_default())
    }

    async fn import_test_model(env: &RegistryEnv, model_id: &str) -> serde_json::Value {
        let (staged_dir, manifest) = staged_model_dir(&env.models_root, model_id);
        let body = serde_json::json!({
            "manifest": manifest,
            "staged_dir": staged_dir.to_string_lossy(),
        });
        let (status, body) = json_request(
            axum::http::Method::POST,
            env.router.clone(),
            "/admin/v1/models",
            body,
        )
        .await;
        assert_eq!(status, StatusCode::OK, "import failed: {body}");
        body
    }

    fn applied_admission_for(model_id: &str) -> AppliedAdmission {
        AppliedAdmission {
            plan_id: format!("plan-{model_id}"),
            applied_at: "2026-12-20T00:00:00Z".to_string(),
            model_id: model_id.to_string(),
            model_revision: "rev-1".to_string(),
            plan_digest: "digest-1".to_string(),
            execution_class: "gpu".to_string(),
            backend: "cuda".to_string(),
            gpu_layers: 999,
            slots: 1,
            context_limit_tokens: 4096,
            kv_format: "q8_0".to_string(),
        }
    }

    #[tokio::test]
    async fn models_import_list_and_status_roundtrip_and_audit() {
        let env = registry_env().await;
        let imported = import_test_model(&env, "test-model").await;
        assert_eq!(imported["model_id"], "test-model");
        assert_eq!(imported["aliases"], serde_json::json!([]));

        let (status, body) = get_json(env.router.clone(), "/admin/v1/models").await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(body["models"].as_array().unwrap().len(), 1);
        assert_eq!(body["models"][0]["model_id"], "test-model");

        let (status, body) =
            get_json(env.router.clone(), "/admin/v1/models/test-model/status").await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(body["format"], "gguf");
        assert!(body["cached_summary"].is_null());
        assert!(body["applied_admission"].is_null());

        // The committed directory exists under the models root, so a delete
        // can later remove real bytes, not just a row.
        assert!(env.models_root.join("test-model").is_dir());
        assert!(env
            .registry
            .lock()
            .unwrap()
            .get("test-model")
            .expect("registry read")
            .is_some());
        assert!(audit_operations(&env.audit)
            .contains(&("admin.models.import".to_string(), "ok".to_string())));
        env.cleanup();
    }

    #[tokio::test]
    async fn models_status_404_for_unregistered_model() {
        let env = registry_env().await;
        let (status, body) = get_json(env.router.clone(), "/admin/v1/models/missing/status").await;
        assert_eq!(status, StatusCode::NOT_FOUND);
        assert_eq!(body["code"], "OKK-MDL-REG-NOT-FOUND");
        env.cleanup();
    }

    #[tokio::test]
    async fn alias_switch_resolves_and_is_audited() {
        let env = registry_env().await;
        import_test_model(&env, "test-model").await;
        import_test_model(&env, "test-model-b").await;

        let (status, _) = json_request(
            axum::http::Method::POST,
            env.router.clone(),
            "/admin/v1/aliases/latest",
            serde_json::json!({ "model_id": "test-model", "confirm": true }),
        )
        .await;
        assert_eq!(status, StatusCode::OK);
        let (status, body) =
            get_json(env.router.clone(), "/admin/v1/models/test-model/status").await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(body["aliases"], serde_json::json!(["latest"]));

        // Switching to another model moves the alias; the old model is left
        // without it (atomic switch, design §5.2).
        let (status, _) = json_request(
            axum::http::Method::POST,
            env.router.clone(),
            "/admin/v1/aliases/latest",
            serde_json::json!({ "model_id": "test-model-b", "confirm": true }),
        )
        .await;
        assert_eq!(status, StatusCode::OK);
        let (_, body) = get_json(env.router.clone(), "/admin/v1/models/test-model/status").await;
        assert_eq!(body["aliases"], serde_json::json!([]));

        // An unknown model ID is refused with the registry not-found code.
        let (status, body) = json_request(
            axum::http::Method::POST,
            env.router.clone(),
            "/admin/v1/aliases/latest",
            serde_json::json!({ "model_id": "no-such-model", "confirm": true }),
        )
        .await;
        assert_eq!(status, StatusCode::NOT_FOUND);
        assert_eq!(body["code"], "OKK-MDL-REG-NOT-FOUND");
        assert!(audit_operations(&env.audit)
            .contains(&("admin.aliases.switch".to_string(), "ok".to_string())));
        env.cleanup();
    }

    #[tokio::test]
    async fn delete_requires_confirm_then_removes_row_and_directory() {
        let env = registry_env().await;
        import_test_model(&env, "test-model").await;

        let (status, body) = json_request(
            axum::http::Method::DELETE,
            env.router.clone(),
            "/admin/v1/models/test-model",
            serde_json::json!({}),
        )
        .await;
        assert_eq!(status, StatusCode::BAD_REQUEST);
        assert_eq!(body["code"], "OKK-ADM-0001");

        let (status, body) = json_request(
            axum::http::Method::DELETE,
            env.router.clone(),
            "/admin/v1/models/test-model",
            serde_json::json!({ "confirm": true }),
        )
        .await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(body["status"], "removed");
        let (status, _) = get_json(env.router.clone(), "/admin/v1/models/test-model/status").await;
        assert_eq!(status, StatusCode::NOT_FOUND);
        assert!(!env.models_root.join("test-model").exists());
        assert!(audit_operations(&env.audit)
            .contains(&("admin.models.delete".to_string(), "ok".to_string())));
        env.cleanup();
    }

    #[tokio::test]
    async fn delete_refused_while_applied_admission_references_model() {
        let env = registry_env().await;
        import_test_model(&env, "test-model").await;
        env.plans
            .lock()
            .unwrap()
            .record_applied(&applied_admission_for("test-model"))
            .expect("record applied admission");

        let (status, body) = json_request(
            axum::http::Method::DELETE,
            env.router.clone(),
            "/admin/v1/models/test-model",
            serde_json::json!({ "confirm": true }),
        )
        .await;
        assert_eq!(status, StatusCode::CONFLICT);
        assert_eq!(body["code"], "OKK-MDL-REG-IN-USE");
        assert!(env.models_root.join("test-model").is_dir());
        assert!(audit_operations(&env.audit)
            .contains(&("admin.models.delete".to_string(), "rejected".to_string())));
        env.cleanup();
    }

    #[tokio::test]
    async fn load_and_unload_refuse_without_applied_admission() {
        let env = registry_env().await;
        import_test_model(&env, "test-model").await;

        let (status, body) = json_request(
            axum::http::Method::POST,
            env.router.clone(),
            "/admin/v1/models/test-model/load",
            serde_json::json!({}),
        )
        .await;
        assert_eq!(status, StatusCode::CONFLICT);
        assert_eq!(body["code"], "OKK-ADM-0007");

        let (status, body) = json_request(
            axum::http::Method::POST,
            env.router.clone(),
            "/admin/v1/models/test-model/unload",
            serde_json::json!({ "confirm": true }),
        )
        .await;
        assert_eq!(status, StatusCode::CONFLICT);
        assert_eq!(body["code"], "OKK-ADM-0007");
        env.cleanup();
    }

    #[tokio::test]
    async fn unload_and_alias_switch_require_confirm() {
        let env = registry_env().await;
        import_test_model(&env, "test-model").await;

        // Unload without a confirm body is refused before any admission
        // or engine interaction (RT-ADMGT-003).
        let (status, body) = json_request(
            axum::http::Method::POST,
            env.router.clone(),
            "/admin/v1/models/test-model/unload",
            serde_json::json!({}),
        )
        .await;
        assert_eq!(status, StatusCode::BAD_REQUEST);
        assert_eq!(body["code"], "OKK-ADM-0001");

        // Alias switch without confirm is refused and the alias is unset.
        let (status, body) = json_request(
            axum::http::Method::POST,
            env.router.clone(),
            "/admin/v1/aliases/latest",
            serde_json::json!({ "model_id": "test-model" }),
        )
        .await;
        assert_eq!(status, StatusCode::BAD_REQUEST);
        assert_eq!(body["code"], "OKK-ADM-0001");
        let (_, body) = get_json(env.router.clone(), "/admin/v1/models/test-model/status").await;
        assert_eq!(body["aliases"], serde_json::json!([]));
        env.cleanup();
    }

    #[tokio::test]
    async fn load_fails_closed_502_when_the_engine_cannot_serve() {
        let env = registry_env().await;
        import_test_model(&env, "test-model").await;
        env.plans
            .lock()
            .unwrap()
            .record_applied(&applied_admission_for("test-model"))
            .expect("record applied admission");

        let (status, body) = json_request(
            axum::http::Method::POST,
            env.router.clone(),
            "/admin/v1/models/test-model/load",
            serde_json::json!({}),
        )
        .await;
        // The engine binary never exists, so the lifecycle call fails; the
        // surface must map it to the registry's 502, never to success.
        assert_eq!(status, StatusCode::BAD_GATEWAY);
        assert_eq!(body["code"], "OKK-ENG-MODEL-CALL-FAILED");
        assert!(audit_operations(&env.audit)
            .contains(&("admin.models.load".to_string(), "rejected".to_string())));
        env.cleanup();
    }

    #[tokio::test]
    async fn precheck_routes_win_over_registry_captures_at_the_shared_prefix() {
        let env = registry_env().await;
        let models = Arc::new(Mutex::new(
            ModelStore::open(&PathBuf::from(":memory:")).expect("in-memory model store"),
        ));
        // The production app nests the PRECHECK router and the registry
        // router at the same prefix; the static PRECHECK paths must still
        // win over the `/{model_id}` capture.
        let router = Router::new()
            .nest(
                "/admin/v1/models",
                model_router(ModelSurfaceState {
                    models,
                    audit: env.audit.clone(),
                }),
            )
            .nest(
                "/admin/v1/models",
                models_admin_router(env.admin_state.clone()),
            );

        let (status, body) = get_json(router.clone(), "/admin/v1/models").await;
        assert_eq!(status, StatusCode::OK);
        assert!(body["models"].is_array());

        let (status, body) = json_request(
            axum::http::Method::POST,
            router,
            "/admin/v1/models/precheck",
            precheck_body(),
        )
        .await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(body["passed"], true);
        env.cleanup();
    }

    #[tokio::test]
    async fn precheck_passes_a_fully_declared_request_and_audits_it() {
        let (router, audit, _models) = model_test_router();
        let (status, body) =
            post_models(router, "/admin/v1/models/precheck", precheck_body()).await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(body["passed"], true);
        assert!(body["rejection_code"].is_null());
        assert_eq!(body["findings"].as_array().unwrap().len(), 0);
        assert_eq!(
            audit_operations(&audit),
            vec![("models.precheck".to_string(), "passed".to_string())]
        );
    }

    #[tokio::test]
    async fn precheck_reports_every_failing_gate_and_audits_the_rejection() {
        let (router, audit, _models) = model_test_router();
        let mut body = precheck_body();
        body["gated"] = serde_json::json!(true);
        body["declared_format"] = serde_json::json!("safetensors");
        body["declared_license"] = serde_json::json!(null);
        let (status, payload) = post_models(router, "/admin/v1/models/precheck", body).await;
        // A rejection is a 200 report, not an HTTP error.
        assert_eq!(status, StatusCode::OK);
        assert_eq!(payload["passed"], false);
        let codes: Vec<&str> = payload["findings"]
            .as_array()
            .unwrap()
            .iter()
            .map(|f| f["code"].as_str().unwrap())
            .collect();
        assert_eq!(
            codes,
            vec![
                "OKK-MDL-FORMAT-UNSUPPORTED",
                "OKK-MDL-LICENSE-UNDECLARED",
                "OKK-MDL-GATE-ACCEPTANCE-REQUIRED",
            ]
        );
        assert_eq!(payload["rejection_code"], "OKK-MDL-FORMAT-UNSUPPORTED");
        assert_eq!(
            audit_operations(&audit),
            vec![("models.precheck".to_string(), "rejected".to_string())]
        );
    }

    #[tokio::test]
    async fn precheck_rejects_malformed_bodies_with_the_config_code() {
        let (router, _audit, _models) = model_test_router();
        let (status, payload) =
            post_models(router, "/admin/v1/models/precheck", serde_json::json!({})).await;
        assert_eq!(status, StatusCode::UNPROCESSABLE_ENTITY);
        assert_eq!(payload["code"], "OKK-CPV-0001");
    }

    #[tokio::test]
    async fn precheck_rejects_unknown_nested_fields_in_the_request_body() {
        let (router, _audit, _models) = model_test_router();
        // Unknown top-level keys are absorbed by the `flatten` catch-all map
        // and dropped before the schema is used; the request still parses.
        let mut body = precheck_body();
        body["unexpected_field"] = serde_json::json!("value");
        let (status, _payload) =
            post_models(router.clone(), "/admin/v1/models/precheck", body).await;
        assert_eq!(status, StatusCode::OK);

        // Unknown keys alongside a malformed nested field must fail closed.
        let mut nested = precheck_body();
        nested["source_ref"] = serde_json::json!({ "inner": "hf:owner/model@main" });
        nested["unexpected_nested"] = serde_json::json!("value");
        let (status, payload) = post_models(router, "/admin/v1/models/precheck", nested).await;
        assert_eq!(status, StatusCode::UNPROCESSABLE_ENTITY);
        assert_eq!(payload["code"], "OKK-CPV-0001");
    }

    #[tokio::test]
    async fn gate_acceptance_is_audited_and_persisted() {
        let (router, audit, models) = model_test_router();
        let (status, body) = post_models(
            router,
            "/admin/v1/models/gate-acceptance",
            serde_json::json!({
                "source_ref": "hf:owner/gated@main",
                "accepted_by": "operator"
            }),
        )
        .await;
        assert_eq!(status, StatusCode::OK);
        let id = body["acceptance_id"].as_str().unwrap();
        assert!(id.starts_with("acc-"));
        let stored = models.lock().unwrap().get_acceptance(id).unwrap();
        assert_eq!(
            stored.expect("stored acceptance").source_ref,
            "hf:owner/gated@main"
        );
        assert_eq!(
            audit_operations(&audit),
            vec![("models.accept_gate".to_string(), "recorded".to_string())]
        );
    }

    #[tokio::test]
    async fn gate_acceptance_requires_both_fields() {
        let (router, _audit, _models) = model_test_router();
        // A missing field fails deserialization (422), fail-closed.
        let (status, payload) = post_models(
            router.clone(),
            "/admin/v1/models/gate-acceptance",
            serde_json::json!({ "source_ref": "hf:owner/gated@main" }),
        )
        .await;
        assert_eq!(status, StatusCode::UNPROCESSABLE_ENTITY);
        assert_eq!(payload["code"], "OKK-CPV-0001");
        // Empty values are audited rejections (400).
        let (status, payload) = post_models(
            router,
            "/admin/v1/models/gate-acceptance",
            serde_json::json!({ "source_ref": "", "accepted_by": "operator" }),
        )
        .await;
        assert_eq!(status, StatusCode::BAD_REQUEST);
        assert_eq!(payload["code"], "OKK-CPV-0001");
    }

    #[tokio::test]
    async fn precheck_honors_only_audited_acceptances_bound_to_the_source() {
        let (router, _audit, models) = model_test_router();

        // An unknown acceptance id is rejected, not silently ignored.
        let mut body = precheck_body();
        body["gated"] = serde_json::json!(true);
        body["acceptance_id"] = serde_json::json!("acc-missing");
        let (status, payload) =
            post_models(router.clone(), "/admin/v1/models/precheck", body.clone()).await;
        assert_eq!(status, StatusCode::CONFLICT);
        assert_eq!(payload["code"], "OKK-MDL-GATE-ACCEPTANCE-REQUIRED");

        // An acceptance for another model does not unlock this request.
        models
            .lock()
            .unwrap()
            .record_acceptance(&GateAcceptance {
                acceptance_id: "acc-other".into(),
                source_ref: "hf:other/model@main".into(),
                accepted_by: "operator".into(),
                accepted_at_unix_ms: 1_700_000_000_000,
            })
            .unwrap();
        body["acceptance_id"] = serde_json::json!("acc-other");
        let (status, payload) =
            post_models(router.clone(), "/admin/v1/models/precheck", body.clone()).await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(payload["passed"], false);
        assert_eq!(
            payload["rejection_code"],
            "OKK-MDL-GATE-ACCEPTANCE-REQUIRED"
        );

        // The matching acceptance unlocks it.
        models
            .lock()
            .unwrap()
            .record_acceptance(&GateAcceptance {
                acceptance_id: "acc-match".into(),
                source_ref: "hf:owner/model@main".into(),
                accepted_by: "operator".into(),
                accepted_at_unix_ms: 1_700_000_000_000,
            })
            .unwrap();
        body["acceptance_id"] = serde_json::json!("acc-match");
        let (status, payload) = post_models(router, "/admin/v1/models/precheck", body).await;
        assert_eq!(status, StatusCode::OK);
        assert_eq!(payload["passed"], true);
    }

    /// Posts to a model route with explicit header control (PR-058 review:
    /// loopback JSON-only guard tests).
    async fn post_models_with_headers(
        router: Router,
        route: &str,
        headers: &[(&str, &str)],
        body: serde_json::Value,
    ) -> (StatusCode, serde_json::Value) {
        let mut builder = axum::http::Request::post(route);
        for (name, value) in headers {
            builder = builder.header(*name, *value);
        }
        let response = router
            .oneshot(
                builder
                    .body(axum::body::Body::from(body.to_string()))
                    .unwrap(),
            )
            .await
            .unwrap();
        let status = response.status();
        let bytes = axum::body::to_bytes(response.into_body(), 1 << 20)
            .await
            .unwrap();
        (status, serde_json::from_slice(&bytes).unwrap())
    }

    #[tokio::test]
    async fn gate_acceptance_rejects_non_json_content_type() {
        let (router, audit, _models) = model_test_router();
        let (status, _) = post_models_with_headers(
            router,
            "/admin/v1/models/gate-acceptance",
            &[("content-type", "application/x-www-form-urlencoded")],
            serde_json::json!({"source_ref": "hf:owner/model@main", "accepted_by": "operator"}),
        )
        .await;
        assert_eq!(status, StatusCode::FORBIDDEN);
        // Nothing was accepted or audited.
        assert!(audit_operations(&audit).is_empty());
    }

    #[tokio::test]
    async fn gate_acceptance_json_media_type_is_case_and_parameter_tolerant() {
        let (router, _audit, _models) = model_test_router();
        // RFC 9110: the media type token is case-insensitive and may carry
        // parameters; both spellings are ordinary operator clients.
        for content_type in [
            "Application/JSON",
            "APPLICATION/JSON",
            "application/json; charset=utf-8",
            "application/json ;charset=UTF-8",
        ] {
            let (status, payload) = post_models_with_headers(
                router.clone(),
                "/admin/v1/models/gate-acceptance",
                &[("content-type", content_type)],
                serde_json::json!({"source_ref": "hf:owner/model@main", "accepted_by": "operator"}),
            )
            .await;
            assert_eq!(status, StatusCode::OK, "{content_type}");
            assert!(payload["acceptance_id"].is_string(), "{content_type}");
        }
    }

    #[tokio::test]
    async fn gate_acceptance_rejects_lookalike_json_media_types() {
        let (router, audit, _models) = model_test_router();
        // A parameter or suffix cannot smuggle a non-JSON type past the
        // guard: only the exact type token counts.
        for content_type in [
            "application/jsonp",
            "text/json",
            "application/jsonx; charset=utf-8",
            "application/xml; type=json",
        ] {
            let (status, _) = post_models_with_headers(
                router.clone(),
                "/admin/v1/models/gate-acceptance",
                &[("content-type", content_type)],
                serde_json::json!({"source_ref": "hf:owner/model@main", "accepted_by": "operator"}),
            )
            .await;
            assert_eq!(status, StatusCode::FORBIDDEN, "{content_type}");
        }
        assert!(audit_operations(&audit).is_empty());
    }

    #[tokio::test]
    async fn gate_acceptance_rejects_cross_origin_requests() {
        let (router, audit, _models) = model_test_router();
        let (status, _) = post_models_with_headers(
            router.clone(),
            "/admin/v1/models/gate-acceptance",
            &[
                ("content-type", "application/json"),
                ("origin", "https://evil.example"),
            ],
            serde_json::json!({"source_ref": "hf:owner/model@main", "accepted_by": "operator"}),
        )
        .await;
        assert_eq!(status, StatusCode::FORBIDDEN);
        assert!(audit_operations(&audit).is_empty());

        // A loopback origin is still accepted.
        let (status, payload) = post_models_with_headers(
            router.clone(),
            "/admin/v1/models/gate-acceptance",
            &[
                ("content-type", "application/json"),
                ("origin", "http://127.0.0.1:7833"),
            ],
            serde_json::json!({"source_ref": "hf:owner/model@main", "accepted_by": "operator"}),
        )
        .await;
        assert_eq!(status, StatusCode::OK);
        assert!(payload["acceptance_id"].is_string());
    }
}
