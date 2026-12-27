//! Fault-injection suite (PR-086; requirements AC-013, NFR-R-010;
//! RT-COMP-006/007, design §14.2).
//!
//! Runner-independent model of the two-process topology: a control plane
//! (`okakid`) that never dies with its worker, and one engine worker
//! (`okaki-engine`) that serves in-flight requests. Faults are injected at
//! deterministic boundaries and the suite asserts *observable* behaviour
//! only: stable structured error codes for affected requests, control-plane
//! survival, no false success, and controlled restart without auto-resume.
//! The state machines under test are the shipped ones: staging/commit
//! decisions reuse [`okaki_precheck::evaluate`], error codes come from the
//! registry (`okaki_errors::codes`), and crash/hang classification mirrors
//! `okaki_supervisor::CrashKind`. No runner, GPU, or network is required,
//! so the suite runs in the Rust workspace CI job.

use okaki_errors::codes;
use okaki_precheck::{evaluate, PrecheckRequest};
use serde::{Deserialize, Serialize};

/// Engine worker state.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum EngineState {
    Ready,
    /// Heartbeat missed past the deadline; supervisor killed the worker.
    Hung,
    Dead,
    /// Reported driver version is below the certified minimum.
    CompatFailClosed,
}

/// Lifecycle of one request issued through the engine worker.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum RequestState {
    InFlight,
    Completed,
    /// Stable structured error; never reported as successful (RT-COMP-007).
    Failed(String),
}

/// One request, identified by the caller-supplied id.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Request {
    pub id: String,
    pub state: RequestState,
}

/// A fault injected into the harness at a deterministic boundary.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Fault {
    /// Engine process killed (crash / supervisor kill).
    Kill,
    /// Engine hung past its heartbeat deadline.
    Hang,
    /// Engine reports a driver version below the certified minimum.
    DriverVersionSpoof {
        reported: u32,
        certified_minimum: u32,
    },
    /// Free capacity on the model-store volume is below the model size.
    DiskFull,
    /// Heap use exceeded the worker heap limit (OS OOM-kill of the worker).
    Oom,
}

/// Runner-independent AC-013 harness.
#[derive(Clone, Debug)]
pub struct Harness {
    /// The control plane never dies with the worker (RT-COMP-006).
    pub control_plane_alive: bool,
    pub engine: EngineState,
    /// In-flight requests, in dispatch order.
    pub in_flight: Vec<Request>,
    /// Requests that reached a terminal state.
    pub settled: Vec<Request>,
    /// Recoverable resources held by the worker (e.g. KV cache, leases).
    pub recoverable_resources: Vec<String>,
    pub free_capacity_bytes: u64,
    pub heap_limit_bytes: u64,
    pub heap_used_bytes: u64,
    pub certified_driver_minimum: u32,
    pub reported_driver_version: u32,
    pub model_loads_enabled: bool,
}

impl Harness {
    pub fn new() -> Self {
        Self {
            control_plane_alive: true,
            engine: EngineState::Ready,
            in_flight: Vec::new(),
            settled: Vec::new(),
            recoverable_resources: Vec::new(),
            free_capacity_bytes: 1_000_000_000,
            heap_limit_bytes: 1_000_000_000,
            heap_used_bytes: 0,
            certified_driver_minimum: 570,
            reported_driver_version: 570,
            model_loads_enabled: true,
        }
    }

    /// Accept a request and put it in flight against the running engine.
    /// Fails closed while the engine is not Ready (hung / dead /
    /// COMPAT_FAIL_CLOSED) — no request is admitted to a dead worker.
    pub fn dispatch(&mut self, id: impl Into<String>) -> Result<(), String> {
        if !self.control_plane_alive {
            return Err("control plane is down".to_string());
        }
        if self.engine != EngineState::Ready {
            return Err(format!("engine not Ready: {:?}", self.engine));
        }
        self.in_flight.push(Request {
            id: id.into(),
            state: RequestState::InFlight,
        });
        Ok(())
    }

    /// Complete an in-flight request. Succeeds only while the engine is
    /// Ready; after a worker fault the request fails with the stable code
    /// and is never reported as successful (RT-COMP-007).
    pub fn complete(&mut self, id: &str) -> Result<(), String> {
        let idx = self
            .in_flight
            .iter()
            .position(|r| r.id == id)
            .ok_or_else(|| format!("request {id} is not in flight"))?;
        match self.engine {
            EngineState::Ready => {
                let mut req = self.in_flight.remove(idx);
                req.state = RequestState::Completed;
                self.settled.push(req);
                Ok(())
            }
            EngineState::Hung => self.fail_with(idx, codes::OKK_ENG_HANG),
            EngineState::Dead => self.fail_with(idx, codes::OKK_ENG_CRASH),
            EngineState::CompatFailClosed => self.fail_with(idx, codes::OKK_ENG_MODEL_CALL_FAILED),
        }
    }

    fn fail_with(&mut self, idx: usize, code: &'static str) -> Result<(), String> {
        let mut req = self.in_flight.remove(idx);
        req.state = RequestState::Failed(code.to_string());
        self.settled.push(req);
        Ok(())
    }

    /// Inject a worker fault at a deterministic boundary. Every variant
    /// asserts the same AC-013 observables: in-flight requests receive a
    /// stable structured error, the control plane survives, and no request
    /// is reported successful after the fault. `DiskFull` is a staging
    /// gate (PRECHECK), not a worker fault, and is handled by
    /// [`Self::stage`].
    pub fn inject(&mut self, fault: Fault) {
        match fault {
            Fault::Kill => self.kill_worker(codes::OKK_ENG_CRASH),
            Fault::Hang => self.kill_worker(codes::OKK_ENG_HANG),
            Fault::DriverVersionSpoof {
                reported,
                certified_minimum,
            } => {
                self.reported_driver_version = reported;
                self.certified_driver_minimum = certified_minimum;
                if reported < certified_minimum {
                    self.engine = EngineState::CompatFailClosed;
                    self.model_loads_enabled = false;
                    let in_flight = std::mem::take(&mut self.in_flight);
                    for mut req in in_flight {
                        req.state =
                            RequestState::Failed(codes::OKK_ENG_MODEL_CALL_FAILED.to_string());
                        self.settled.push(req);
                    }
                }
            }
            Fault::DiskFull => {
                self.free_capacity_bytes = 0;
            }
            Fault::Oom => {
                self.heap_used_bytes = self.heap_limit_bytes + 1;
                self.kill_worker(codes::OKK_ENG_CRASH);
            }
        }
    }

    fn kill_worker(&mut self, code: &'static str) {
        self.engine = EngineState::Dead;
        self.recoverable_resources.clear();
        let in_flight = std::mem::take(&mut self.in_flight);
        for mut req in in_flight {
            req.state = RequestState::Failed(code.to_string());
            self.settled.push(req);
        }
    }

    /// Re-validate the reported driver version after drift (design §7.2):
    /// a mismatch fails closed into `COMPAT_FAIL_CLOSED` until restart,
    /// with the control plane live throughout.
    pub fn revalidate_driver(&mut self) -> EngineState {
        if self.reported_driver_version < self.certified_driver_minimum {
            self.engine = EngineState::CompatFailClosed;
            self.model_loads_enabled = false;
        } else {
            self.engine = EngineState::Ready;
            self.model_loads_enabled = true;
        }
        self.engine
    }

    /// Stage a model through PRECHECK (size vs free capacity gate).
    /// A full disk (`Fault::DiskFull`) rejects with
    /// `OKK-MDL-CAPACITY-INSUFFICIENT` before any byte is staged.
    pub fn stage(&self, expected_size_bytes: u64) -> Result<(), Vec<String>> {
        let report = evaluate(
            &PrecheckRequest {
                source_ref: "hf:okaki/test-model@rev1".to_string(),
                expected_size_bytes,
                free_capacity_bytes: self.free_capacity_bytes,
                declared_format: "gguf".to_string(),
                declared_license: Some("Apache-2.0".to_string()),
                gated: false,
            },
            None,
        );
        if report.passed {
            Ok(())
        } else {
            Err(report
                .rejected_codes()
                .into_iter()
                .map(str::to_string)
                .collect())
        }
    }

    /// Controlled restart: a fresh worker, empty in-flight set. Restart
    /// never auto-resumes in-flight requests (design §10.2) — settled
    /// failures stay failed, and only new dispatches may complete.
    pub fn restart(&mut self) {
        self.engine = EngineState::Ready;
        self.model_loads_enabled = true;
        self.heap_used_bytes = 0;
        debug_assert!(self.in_flight.is_empty(), "restart with in-flight requests");
    }

    /// `GET /healthz` answered from the control plane: alive iff the
    /// control plane is alive, regardless of engine state (OBS-005).
    pub fn healthz(&self) -> bool {
        self.control_plane_alive
    }

    /// `GET /readyz` reflects the engine: ready only when Ready.
    pub fn readyz(&self) -> &'static str {
        match self.engine {
            EngineState::Ready => "healthy",
            EngineState::Hung | EngineState::Dead => "not_ready",
            EngineState::CompatFailClosed => "degraded",
        }
    }
}

impl Default for Harness {
    fn default() -> Self {
        Self::new()
    }
}
