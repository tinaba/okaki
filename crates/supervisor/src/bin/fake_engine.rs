//! Test double for `okaki-engine` implementing the supervisor contract
//! (bootstrap stdin lines, bound-port stdout line, gRPC surface, instance
//! token check, SHUTDOWN). Behavior is selected with `OKAKI_FAKE_MODE`:
//!   healthy (default) | compat | hang | crash_after:<ms>
#![allow(clippy::result_large_err)] // tonic Status size is upstream API shape

use okaki_proto::engine::v1 as pb;
use okaki_proto::engine::v1::diagnostics_server::{Diagnostics, DiagnosticsServer};
use okaki_proto::engine::v1::lifecycle_server::{Lifecycle, LifecycleServer};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Duration;
use tonic::{Request, Response, Status};

static HANG: AtomicBool = AtomicBool::new(false);

fn state_for_mode(mode: &str) -> pb::EngineState {
    if mode == "compat" {
        pb::EngineState::CompatFailClosed
    } else {
        pb::EngineState::Ready
    }
}

fn require_token(md: &tonic::metadata::MetadataMap) -> Result<(), Status> {
    md.get("x-okaki-instance-token")
        .filter(|v| !v.is_empty())
        .map(|_| ())
        .ok_or_else(|| Status::unauthenticated("OKK-SEC-0102: missing instance token"))
}

async fn maybe_hang() {
    if HANG.load(Ordering::Relaxed) {
        // Never answer: lets the supervisor exercise its miss-deadline.
        tokio::time::sleep(Duration::from_secs(3600)).await;
    }
}

struct Fake;

#[tonic::async_trait]
impl Lifecycle for Fake {
    async fn handshake(
        &self,
        req: Request<pb::HandshakeRequest>,
    ) -> Result<Response<pb::HandshakeResponse>, Status> {
        require_token(req.metadata())?;
        // Handshake never hangs: hang mode exercises the heartbeat
        // miss-deadline path after the engine reports RUNNING.
        let inner = req.into_inner();
        Ok(Response::new(pb::HandshakeResponse {
            proto_major: inner.proto_major,
            proto_minor: inner.proto_minor,
            capability_bitmap: 1,
            build_version: "fake-0.0.0".to_string(),
            accepted: true,
            rejection_reason: String::new(),
        }))
    }

    async fn load(
        &self,
        _req: Request<pb::LoadRequest>,
    ) -> Result<Response<pb::LoadResponse>, Status> {
        Err(Status::unimplemented("fake engine does not load models"))
    }

    async fn unload(
        &self,
        _req: Request<pb::UnloadRequest>,
    ) -> Result<Response<pb::UnloadResponse>, Status> {
        Err(Status::unimplemented("fake engine does not load models"))
    }
}

#[tonic::async_trait]
impl Diagnostics for Fake {
    async fn health(
        &self,
        req: Request<pb::HealthRequest>,
    ) -> Result<Response<pb::EngineHealth>, Status> {
        require_token(req.metadata())?;
        maybe_hang().await;
        Ok(Response::new(pb::EngineHealth {
            state: state_for_mode(&mode()) as i32,
            compat_decision: "fake decision".to_string(),
            active_routes: vec!["fake/health".to_string()],
            nvml: None,
            certification_watermark: "fake".to_string(),
        }))
    }

    async fn snapshot(
        &self,
        req: Request<pb::SnapshotRequest>,
    ) -> Result<Response<pb::EngineSnapshot>, Status> {
        require_token(req.metadata())?;
        maybe_hang().await;
        let now = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_millis() as u64;
        Ok(Response::new(pb::EngineSnapshot {
            health: Some(pb::EngineHealth {
                state: state_for_mode(&mode()) as i32,
                compat_decision: "fake decision".to_string(),
                active_routes: vec!["fake/health".to_string()],
                nvml: None,
                certification_watermark: "fake".to_string(),
            }),
            snapshot_unix_ms: now,
            last_heartbeat_unix_ms: now,
        }))
    }
}

fn mode() -> String {
    std::env::var("OKAKI_FAKE_MODE").unwrap_or_else(|_| "healthy".to_string())
}

#[tokio::main]
async fn main() -> Result<(), Box<dyn std::error::Error>> {
    // Bootstrap: block until TOKEN= and MATRIX_PATH= arrive; EOF first => 2.
    {
        let stdin = std::io::stdin();
        let mut token = false;
        let mut matrix = false;
        for line in stdin.lines() {
            let line = line?;
            match line.as_str() {
                "SHUTDOWN" => std::process::exit(0),
                s if s.starts_with("TOKEN=") => token = !s["TOKEN=".len()..].is_empty(),
                s if s.starts_with("MATRIX_PATH=") => {
                    matrix = !s["MATRIX_PATH=".len()..].is_empty()
                }
                _ => {}
            }
            if token && matrix {
                break;
            }
        }
        if !(token && matrix) {
            eprintln!("fake-engine: stdin closed before TOKEN= and MATRIX_PATH=");
            std::process::exit(2);
        }
    }

    let mode = mode();
    if mode == "hang" {
        HANG.store(true, Ordering::Relaxed);
    }
    if let Some(ms) = mode.strip_prefix("crash_after:") {
        let ms: u64 = ms.parse().unwrap_or(1000);
        tokio::spawn(async move {
            tokio::time::sleep(Duration::from_millis(ms)).await;
            std::process::exit(3);
        });
    }

    let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await?;
    let addr = listener.local_addr()?;
    let port = addr.port();
    // Release the port; tonic rebinds immediately (test-only race window).
    drop(listener);
    println!("OKAKI_BOUND_PORT={port}");
    use std::io::Write;
    std::io::stdout().flush()?;

    // Remaining stdin lines: SHUTDOWN => graceful exit.
    tokio::task::spawn_blocking(|| {
        let stdin = std::io::stdin();
        // IO errors here mean stdin is gone; nothing to do but stop watching.
        #[allow(clippy::lines_filter_map_ok)]
        for line in stdin.lines().flatten() {
            if line == "SHUTDOWN" {
                std::process::exit(0);
            }
        }
    });

    tonic::transport::Server::builder()
        .add_service(DiagnosticsServer::new(Fake))
        .add_service(LifecycleServer::new(Fake))
        .serve(addr)
        .await?;
    Ok(())
}
