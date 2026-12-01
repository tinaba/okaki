use axum::{
    extract::{Request, State},
    http::{HeaderValue, StatusCode},
    middleware::{self, Next},
    response::Response,
    routing::{get, Router},
    Json,
};
use errors::{codes, ErrorCode, OkakiError};
use fs2::FileExt;
use okaki_config::{
    evaluate_runtime_compatibility, load_compatibility_matrix, load_default, validate_bind,
    DetectedRuntime, RootConfig,
};
use rusqlite::{params, Connection};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::{
    fs::{self, OpenOptions},
    net::SocketAddr,
    path::PathBuf,
    sync::{Arc, Mutex},
    time::{SystemTime, UNIX_EPOCH},
};
use tokio::net::TcpListener;
use uuid::Uuid;

#[derive(Clone, Debug, Serialize, Deserialize, Default)]
struct ServiceStatus {
    ready: bool,
    engine_state: String,
    worker: String,
    certification: String,
}

#[derive(Clone)]
struct AppState {
    _config: RootConfig,
    status: Arc<Mutex<ServiceStatus>>,
    _audit: Arc<Mutex<AuditStore>>,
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

fn app_router(state: AppState) -> Router {
    Router::new()
        .route("/healthz", get(healthz))
        .route("/readyz", get(readyz))
        .route("/admin/v1/version", get(version))
        .route("/admin/v1/health", get(admin_health))
        .with_state(state)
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

fn runtime_compatibility_state() -> String {
    let env_gpu =
        std::env::var("OKAKI_GPU_MODEL").unwrap_or_else(|_| "NVIDIA GeForce RTX 3090".to_string());
    let env_compute =
        std::env::var("OKAKI_GPU_COMPUTE_CAPABILITY").unwrap_or_else(|_| "8.6".to_string());
    let env_driver = std::env::var("OKAKI_DRIVER_VERSION").unwrap_or_else(|_| "570.74".to_string());
    let env_cuda =
        std::env::var("OKAKI_CUDA_RUNTIME_VERSION").unwrap_or_else(|_| "12.6".to_string());
    let env_cublas = std::env::var("OKAKI_CUBLASLT_VERSION").unwrap_or_else(|_| "12.6".to_string());
    let env_nvml = std::env::var("OKAKI_NVML_VERSION").unwrap_or_else(|_| "12.6".to_string());

    let detected = DetectedRuntime {
        gpu_model: env_gpu,
        compute_capability: env_compute,
        driver_version: env_driver,
        cuda_runtime_version: env_cuda,
        cublaslt_version: env_cublas,
        nvml_version: env_nvml,
    };

    for candidate in [
        PathBuf::from("schema/compatibility.yaml"),
        PathBuf::from("../schema/compatibility.yaml"),
    ] {
        if let Ok(matrix) = load_compatibility_matrix(&candidate) {
            return match evaluate_runtime_compatibility(&matrix, &detected) {
                Ok(_) => "healthy".to_string(),
                Err(_) => "compat_fail_closed".to_string(),
            };
        }
    }

    "not_ready".to_string()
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
        engine_state: runtime_compatibility_state(),
        worker: "none".to_string(),
        certification: "experimental".to_string(),
    }));

    let state = AppState {
        _config: config.clone(),
        status: status.clone(),
        _audit: audit_store,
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

    axum::serve(listener, app_router(state).into_make_service())
        .await
        .map_err(|e| {
            OkakiError::new(
                ErrorCode(codes::OKK_SRV_OVERLOADED),
                format!("http shell failed: {e}"),
            )
        })?;

    Ok(())
}
