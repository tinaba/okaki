# Okaki LLM Inference Engine — Basic Design Document

**Version:** 0.0.11  
**Status:** Reviewed — role review dispositions applied (see `docs/design-review.md`); unified-view process-boundary adjudication applied (Round 3, PB-01…PB-11); M3 metadata-boundary decision recorded (OD-7); M3 tensor type-code acceptance recorded (OD-8); M3 SHA-256 provider decision recorded (OD-9); M3 pre-tokenizer subset decision recorded (OD-11); M3 merge encoding decision recorded (OD-10); M5 model-path contract decision recorded (OD-12); OD-1 console framework decision recorded (OKK-DEC-20261225-01, PR-069/#81)
**Normative language:** English (per requirements §1.2)  
**Normative input:** `docs/requirements.md` v0.0.1 plus the functional requirements addendum below  
**Change history:** 0.0.1 — initial basic design by Principal Software Engineer; 0.0.2 — review findings applied (TF-01/02/03/04, EE-01/02/03(P1)/04/05(P1), PM-01/02/03/04; PM-05 and TF-05 rejected with rationale in `docs/design-review.md`); 0.0.3 — unified-view process-boundary adjudication applied (PB-01…PB-11: split retained and full merge rejected; NVML single ownership; control-plane answer-path independence; startup bind ordering; engine-startup failure taxonomy; startup lock/lease + §10.4 lifecycle; MSI stop order; status and bundle surfaces; handshake boundary-invariance; runbook/registry planning; single-binary role re-exec deferred behind gates); 0.0.4 — GGUF lint and metadata-extraction ownership recorded as §16 OD-7 (split: engine owns the full parse and computes `chat_template_digest`; control plane performs a minimal bounded header/tensor-table lint only and owns the registration summary cache), applied to §3.2 and §8 step 4; issue #112; 0.0.5 — GGUF tensor type-code acceptance recorded as §16 OD-8 (removed IDs rejected at tensor-table parse; the accepted set is deliberately not pinned and `kMaxGgufTensorType` stays a ceiling), applied to §3.2 module `loader`; observed facts and refresh rule pinned in `docs/references/gguf-spec.md`; issue #129; 0.0.6 — SHA-256 provider for `chat_template_digest` recorded as §16 OD-9 (first-party implementation in `okaki_core`; `engine/vcpkg.json` and §7 unchanged), issue #156; tokenizer key facts observed and pinned in `docs/references/gguf-spec.md` and the undefined `tokenizer.ggml.merges` element encoding opened as §16 OD-10 (unresolved; tokenizer load stays merge-agnostic), issue #157; 0.0.7 — pre-tokenizer subset recorded as §16 OD-11 (bounded subset per tokenizer family with the same force as the Jinja subset; the model's actual `tokenizer.ggml.pre` regex checked against it at load and a model outside it refused at §8 step 4 VERIFY with `OKK-TKN-UNSUPPORTED`; no byte-level fallback split; the checked pre-tokenizer identity is part of the tokenizer identity, RT-MOD-006/011), applied to §7.3 and §8 step 4; `OKK-TKN-UNSUPPORTED` registered in `schema/errors.yaml`; issue #162; 0.0.8 — merge encoding recorded as §16 OD-10 (option B: the de-facto `tokenizer.ggml.merges` element form — two vocabulary strings joined by exactly one ASCII space, split at the first space — pinned as a separately sourced observation `gguf-spec-merges-element` in `docs/references/gguf-spec.md`; array order is precedence, application iterative lowest-index-first within each piece; the whole table is validated at load and refused fail-closed; a residual piece with no vocabulary entry fails the encode with no byte-split fallback), applied to §7.3 and §8 step 4; `OKK-TKN-MERGE-DEPENDENT` narrows to "merge table present but rejected by validation" and `OKK-TKN-MALFORMED` extends to merge element-shape malformations in `schema/errors.yaml`; issue #157; 0.0.9 — BPE merge application implemented per §16 OD-10 (`BpeMergeTable` in `okaki_core`: load-time whole-table validation with fail-closed refusal, iterative lowest-index-first fixpoint application within a piece), applied to §7.3 and §8 step 4; §16 OD-10's empty-piece refusal corrected to the registry's grouping (element-shape malformations, including an empty piece, report `OKK-TKN-MALFORMED`; the semantic group reports `OKK-TKN-MERGE-DEPENDENT`), and the `merges` paragraph of `docs/references/gguf-spec.md` updated from "accepted only when empty" to validated-and-retained; issue #160; 0.0.10 — admission plan history recorded: dry-run plans persist with their structured advisories (`{suggestion_kind, field, target_value, expected_effect, kb_id}`) and are exposed via `GET /admin/v1/admission/plans` and `GET /admin/v1/admission/plans/{id}`; CLI and API render advisories through one canonical compact-JSON renderer pinned by a golden fixture (PR-032; RT-ADM-008, PM-03); `OKK-ADM-0003`/`OKK-ADM-0004` registered in `schema/errors.yaml`; issue #44; 0.0.11 — engine model-path contract recorded as §16 OD-12 (option A: `LoadRequest` carries a registry ID plus file SHA-256 digest; the engine verifies the digest before mapping and fails closed on mismatch or a missing locator), applied to Appendix A `Lifecycle.Load` sketch; issue #188; 0.0.11 — OD-1 resolved to Leptos CSR (OKK-DEC-20261225-01), evidence in docs/references/od-1-spike.md, issue #81

## 0. Functional Requirements Addendum Mapping

The following requirements were provided outside the requirements document and are normative inputs to this design:

| ID | Addendum requirement | Design decision |
|---|---|---|
| ADD-1 | Core engine (service) shall be developed in a language with high affinity to GPU vendor libraries (e.g., C++) | D1: Runtime Core, Backend Adapters, and Worker Process in C++20 (requirements §3.1, RT-BE-001) |
| ADD-2 | The core engine shall be controlled via CLI and via a web administration console through an API | D2/D3/D4: management API is the single control surface; CLI and web console are clients of it (RT-ADMGT-001) |
| ADD-3 | Web administration console shall be developed in a language commonly chosen for frontends that runs on small resources (e.g., Rust) | D3: web console as a Rust → WebAssembly single-page application served by the control plane |

## 1. Design Goals and Constraints

1. **Certified single-GPU first release** on Windows 11 x64 + RTX 3090 + CUDA/cuBLASLt/NVML (requirements §2.2), with the architecture retaining extension points for portable and multi-GPU phases (§2.4, §16) without implying they are implemented.
2. **Fail-closed everywhere it matters:** compatibility, admission, quality policy, security configuration, and grammar constraints must fail closed (§10, §11, §6).
3. **Supportability as a first-class feature:** stable error codes, route reporting, correlation IDs, and diagnostic bundles must let a support engineer reproduce a customer state from exported artifacts alone (OBS-*, RT-BE-007).
4. **Control-plane survivability:** worker failure never takes down administration, health, or diagnostics (RT-COMP-003, RT-COMP-006).
5. **No silent semantic change** under any runtime profile (RT-QI-*).
6. **Build-versus-buy discipline** per ARC-001/ARC-002 and the independent specification policy (REF-*).

### Non-goals (first release)

Multi-GPU execution, model splitting, non-loopback certified exposure, NVMe-dependent execution, and portable-backend certification (§2.4). Interfaces shall not preclude them (RT-MGPU-002).

## 2. Process and Deployment Model

### 2.1 Binaries

| Binary | Language | Role |
|---|---|---|
| `okakid.exe` | Rust | Control plane daemon: supervises the engine process; hosts the inference API, management API, web console static assets, model acquisition, registry, audit, metrics, and diagnostics. Single long-lived service. |
| `okaki-engine.exe` | C++20 | Runtime Core + NVIDIA Backend Adapter, running as a failure-isolated worker process (§3.1 "Worker Processes"). Exactly one engine process is active by default in the first release. |
| `okakictl.exe` | Rust | Administration CLI. Thin client of the management API; no privileged in-process path (design invariant under ADD-2 — see `docs/design-review.md` PB-11; RT-ADMGT-004 governs its status/error codes). |
| `okaki-web` | Rust → WebAssembly | Web administration console (CSR SPA). Static assets embedded in/served by `okakid`. Pure API client, zero business logic. |

### 2.2 Deployment topology

```mermaid
graph LR
  subgraph Host[Windows 11 x64 host]
    UI[okaki-web SPA<br/>browser, loopback]
    CLI[okakictl.exe]
    subgraph CP[okakid.exe — Control Plane, Rust]
      API[Inference API]
      MGT[Management API]
      REG[Model Registry<br/>acquisition + staging]
      AUD[Audit + Store]
      DIAG[Diagnostics + Metrics]
      SUP[Engine Supervisor]
    end
    subgraph W[okaki-engine.exe — Runtime Core, C++]
      SCH[Scheduler + Batching]
      KV[KV Cache + Memory Mgr]
      PLN[Admission Planner]
      BA[Backend Abstraction]
      NV[CUDA / cuBLASLt / NVML Adapter]
    end
    DB[(SQLite: registry,<br/>audit, plans)]
    ST[(Model cache<br/>staging + ready)]
  end
  UI -->|loopback HTTP| MGT
  CLI -->|loopback HTTP| MGT
  API -->|gRPC streaming + token| W
  SUP -->|spawn / heartbeat / restart| W
  REG --> ST
  CP --> DB
  NV --> GPU[NVIDIA RTX 3090<br/>NVML]
```

- `okakid` binds **only** `127.0.0.1` (inference) and `127.0.0.1` (management, separate address/port configurable for future separation — RT-ADMGT-005, SEC-001/002/004).
- The engine binds only `127.0.0.1` on a kernel-assigned ephemeral port; it is reachable only by `okakid` holding the instance token (D5).
- Process ownership: `okakid` spawns and monitors the engine; the engine never spawns `okakid`. Engine death never brings down the control plane (RT-COMP-006).
- **NVML single ownership:** NVML is linked and queried only by `okaki-engine`. All control-plane GPU surfaces (metrics, `/admin/v1/gpu`, web console, bundles) consume the engine's `Snapshot`/`Health` responses (§5.2, Appendix A), cached with freshness stamps. No control-plane code path links NVML (Round 3, PB-03).
- **Single startup lock and worker lease:** `okakid` holds a named system mutex for its installation while running; the supervisor records a worker lease (PID + process start time) for each engine it spawns. On startup `okakid` reaps same-version engine processes not covered by a live lease (§10.4) — orphaned engines otherwise double-charge VRAM and corrupt worker counters (RT-MEM-003 class, OBS-001).

### 2.3 Startup sequence

1. `okakid` loads and validates configuration; invalid or non-loopback bind config fails closed (SEC-002).
2. `okakid` opens stores, runs registry/audit migrations, loads compatibility matrix revision.
3. `okakid` spawns the engine with an instance token (via process stdin, never command line — SEC-005) and the compatibility matrix location.
4. Engine initializes: NVML enumeration → CUDA driver/runtime/cuBLASLt/NVML version validation against the machine-readable compatibility matrix (RT-BE-005, RT-COMP-001); handshake with `okakid` (version + capabilities).
   - Uncertified combination → engine reports `COMPAT_FAIL_CLOSED`; model load disabled; health, CLI, diagnostics, and management API remain fully available (RT-COMP-002/003/004, AC-002).
5. `okakid` binds HTTP and begins serving `GET /healthz` / `GET /readyz` **before** the engine reaches `READY` or `COMPAT_FAIL_CLOSED`; until then `/readyz` reports `not_ready` answered from memory-resident state only — HTTP availability never waits on the engine, NVML, or a boot deadline (answer path: §5.1; Round 3, PB-04).
6. Engine reaches `READY` or `COMPAT_FAIL_CLOSED`; `/readyz` reflects it (`healthy | degraded | not_ready`, RT-COMP-008). When configured, the default model alias is auto-loaded after `READY` via an admission plan. An engine launch still failing after the boot deadline falls under the normal restart/quarantine policy (§10.2, `OKK-BOOT-RACE`).

### 2.4 Lifecycle states

Control plane: `STOPPED → STARTING → READY(compat_ok) → READY(degraded) → COMPAT_FAIL_CLOSED → STOPPING`.  
Engine process: `INITIALIZING → COMPAT_FAIL_CLOSED | READY | LOADING | LOADED | DEGRADED | TERMINATED`.  
A `DEGRADED` state (e.g., GPU temperature/power limit breach, display-reserve drift, repeated soft faults) is distinct from `not_ready`/`COMPAT_FAIL_CLOSED`; both are exported to `/readyz`, metrics, CLI, and web console (RT-COMP-008, RT-COMP-004). A stall originating in GPU/NVML work marks the engine `DEGRADED` and blocks **only new model loads and admission operations**; health endpoints, CLI, and the management API keep answering from cached state within their latency budgets (§5.1, §5.2, PB-04).

## 3. Component Design

### 3.1 Control plane (`okakid`, Rust)

| Module | Responsibilities | Key requirements |
|---|---|---|
| `api-infer` | OpenAI Chat Completions / Responses, Anthropic Messages adapters; SSE streaming; compatibility-profile policy engine (supported/ignored/rejected field tables); correlation ID minting (RT-API-006); cancellation propagation to engine stream (RT-API-007); structured error mapping incl. 429 + `Retry-After` (RT-SRV-008, RT-SRV-012) | RT-API-*, RT-SRV-008/012 |
| `api-mgmt` | `/admin/v1`: models (list/import/status/delete/alias), admission dry-run/apply, runtime profiles + allowlist management, health, config view, metrics, diagnostics export, audit query, engine control; confirmation semantics for destructive ops (`--force` / UI confirm — RT-ADMGT-003); stable status/error codes (RT-ADMGT-004) | RT-ADMGT-* |
| `compat` | Loads/validates the machine-readable compatibility matrix; renders diagnostics with detected vs. expected versions and remediation; developer-mode override handling (certification-invalidating, audited) | RT-COMP-* |
| `models` | Acquisition orchestrator: immutable revision resolution, pre-download capacity/format/license/auth evaluation, staging area, resume-safe downloads, SHA-256 verification, atomic manifest commit, stale staging cleanup, gated-model credential handling (env/interactive only; never persisted), remote code execution permanently disabled | RT-MOD-* |
| `registry` | SQLite-backed model registry (immutable revisions, aliases, manifests), plan history, audit writer | RT-MOD-011/012, SEC-008 |
| `supervisor` | Engine spawn/monitor/restart policy, instance token, heartbeat, last-known-good engine snapshot cache for diagnostics; holds the startup lock and worker lease, reaps unleased same-version engines at startup (§10.4) | RT-COMP-* |
| `diag` | Metrics aggregation + Prometheus text endpoint; log pipeline with stable event codes; diagnostic bundle builder (bounded time/size, secret redaction, works without a live engine using cached engine snapshots); GPU-derived gauges served from the engine-snapshot cache, never from a direct NVML call (PB-03) | OBS-* |

### 3.2 Runtime Core (`okaki-engine`, C++)

| Module | Responsibilities | Key requirements |
|---|---|---|
| `gpu/init` | NVML initialization and enumeration — the engine is the **sole NVML link owner** in the process tree (Round 3, PB-03); GPU UUID first-class identity (RT-BE-004), CUDA context creation, version validation, pinned-memory pool | RT-BE-* |
| `loader` | Independent GGUF reader per the public GGUF file-format specification; bounded, hardened parsing (SEC-006); metadata extraction (architecture, quantization, tokenizer, chat template); tokenizer load; chat-template capability check (§7.3). The engine is the **single full-parse owner**: it reports the parsed summary (metadata, tokenizer identity, `chat_template_digest`) to the control plane, which stores it in the registration summary cache and never parses tensor data or metadata KV payloads itself (OD-7). Untrusted tensor `type` codes are refused at the tensor-table boundary: a code upstream has left unassigned is rejected rather than accepted up to the format ceiling (OD-8) | RT-MOD-*, SEC-006 |
| `planner` | Admission planning: execution-class classification, placement search, memory budget model (§6), capability-matrix gate, immutable plan digest | RT-MEM-*, RT-ADM-*, RT-OP-004 |
| `scheduler` | Bounded request queue (default 128, configurable in documented safe range), FIFO-with-aging fairness within priority classes, timeout (default 30 s), overload decisions surfaced to control plane with load estimates for `Retry-After`, re-admission gate on slot/context changes | RT-SRV-* |
| `batch` | Continuous batching, micro-batch composition, slot lifecycle, cancellation removal | RT-SRV-003/009/010 |
| `kv` | Paged KV-cache block manager sized by admission; format tracked as admission input so format change invalidates plans (RT-ADM-007) | RT-SRV-002, RT-MEM-* |
| `exec` | Layer-execution loop honoring GPU/CPU contiguous placement (RT-MEM-001/002); attention, dequant, norm, RoPE, elementwise, logits; CUDA streams and async transfers | RT-MEM-*, RT-OP-* |
| `sample` | Sampling (greedy, temperature, top-k/p) and grammar/JSON-Schema constrained decoding; enforce-or-reject before generation | RT-API-008 |
| `backend` | Backend abstraction interface + cuBLASLt GEMM foundation + NVML telemetry source (fed by `gpu/init`, the single NVML owner; relayed to the control plane only via `Snapshot`, Appendix A); vendor types isolated here (ARC-003/004); algorithm-selection cache keyed exactly per RT-BE-009/010 | ARC-*, RT-BE-* |
| `diag-routes` | Per-operation-class route reporter consumed by control-plane diagnostics (no per-token logging) | RT-OP-006 |

### 3.3 Extension points retained (not implemented)

- `BackendAdapter` interface with device UUID fields on every operation/context type → future portable backend and multi-GPU inventory without public-semantics changes (RT-MGPU-002/003, RT-PORT-002).
- Admission plan already carries `device_id` (reserved, single-valued) so future per-GPU placement does not change the plan schema.
- Worker model allows one model instance per worker process in later phases (requirements §22 Phase 3) — the supervisor is multi-worker-capable structurally but first release runs one.

## 4. Language and Dependency Selection

### D1: Core engine — C++20 (MSVC / Windows x64)

Rationale: CUDA, cuBLASLt, and NVML expose C/C++ APIs natively (ADD-1); deterministic memory and zero-GC pause behavior is required for decode-latency NFRs (§13); no language layer may sit between the scheduler and stream synchronization. ARC-001 is satisfied by using vendor libraries for the certified numerical and monitoring paths.

### D2: Control plane, CLI, acquisition — Rust

Rationale: stable async runtime (tokio) for streaming HTTP/SSE fan-out; strong memory safety for the component that parses model metadata paths and holds credentials and audit state; single static binaries for Windows. The management API being the only control surface satisfies ADD-2 (RT-ADMGT-*). CLI is a thin HTTP client, trivially within the 200 ms/10 s targets (NFR-P-001/005).

### D3: Web administration console — Rust → WebAssembly

Choice: **Leptos (CSR mode) + `web-sys`**, bundled with Trunk into a small static bundle (initial choice; Dioxus CSR is the documented alternative — both are candidate libraries pending REF-004…REF-006 verification, not license conclusions). Served as static assets by `okakid` on the same loopback origin as the management API; no separate web server, no Node runtime on the operator machine (ADD-3, small resource footprint).

Normative constraint: the console contains **no business logic**; every user-visible decision comes from the management API. CLI↔API↔UI feature parity for the certified feature set is verified by a parity test suite (RT-ADMGT-001).

Console rendering requirements (review PM-03/PM-04, EE-02): (a) the admission view renders the planner's structured advisory — limiting resource, largest feasible plan, and one actionable next step per entry with a KB link (review PM-03); (b) a quarantined engine state renders with the restart count and last error code in the console and CLI status header (review EE-02); (c) a persistent banner shows the certification watermark `CERTIFIED | OVERRIDE(UNCERTIFIED) | EXPERIMENTAL(UNCERTIFIED)` sourced from the single compatibility-decision object, never rendered from surface-local logic.

### 4.1 Library selection order applied (ARC-002)

| Concern | Choice | Order position | Status |
|---|---|---|---|
| GEMM | cuBLASLt | Vendor | Baseline certified (RT-BE-003) |
| GPU telemetry | NVML | Vendor | Baseline certified (RT-BE-004); linked by `okaki-engine` only (PB-03) |
| GPU kernels (dequant, attention, RMSNorm/LayerNorm, RoPE, softmax, activation, KV ops) | Project CUDA kernels after vendor options are recorded as not applicable | Independent algorithm / project implementation | Capability-matrix rows per RT-OP-*; custom-kernel gate ARC-005/006 applies to any optimized replacement of a project kernel |
| GGUF parsing / tokenizer / template | Independent implementation from public specification | Independent specification | llama.cpp/ggml are **candidate references only** (REF-002, REF-004…006); no code reuse without approved dependency record |
| HTTP/SSE server, gRPC, SQLite, crypto | axum, tonic/prost, rusqlite, RustCrypto (Rust); gRPC/protobuf (C++) | Standards-based open source | Runtime Library Records required before bundling (OSS-004/005/006) |

**Decision on llama.cpp:** forking or embedding llama.cpp/ggml compute is rejected for first release: REF-002 prohibits copying; the independent specification policy (REF-003) requires the design to rest on this project's records; ARC-001/ARC-004 require vendor-library preference and vendor-free core semantics. Accepted alternative: build a GGUF/tokenizer **conformance vector suite** from public specifications and approved community test vectors (license-verified per REF-004) as the correctness oracle.

### 4.2 Supply chain

Every third-party component is a Runtime Library Record (requirements Appendix A.2 shape) before it is linked; SBOM generation in release CI (OSS-002); dependency-update policy triggers per-component review (OSS-007). CUDA runtime/cuBLASLt/NVML are required at runtime, not bundled, unless a Runtime Library Record confirms redistributability (OSS-006 order).

## 5. Interfaces

### 5.1 Inference HTTP API (loopback)

Endpoints: `POST /v1/chat/completions`, `POST /v1/responses`, `POST /v1/messages` (+ SSE streaming variants); `GET /healthz`, `GET /readyz`, `GET /metrics`.

Each compatibility profile (documented per RT-API-004, versioned under `docs/api/`): supported / ignored / rejected field tables, streaming event tables, finish-reason mapping, tool-call behavior, tested client versions. Semantic-changing unsupported fields are rejected, never ignored (RT-API-005).

Structured error envelope (all surfaces):

```json
{
  "error": {
    "code": "OKK-SRV-OVERLOADED",
    "message": "Bounded request queue is full (128).",
    "correlation_id": "01J8X...",
    "retry_after_ms": 850,
    "remediation_kb": "OKK-KB-0042"
  }
}
```

**Error-code registry:** one machine-readable registry (`docs/errors.yaml`) is the single source of truth: stable code, severity, originating component, user explanation, remediation steps, KB identifier, and HTTP/protocol mapping. Registry entries are generated into the public docs site and into diagnostic bundles; codes are append-only forever (RT-BE-007, RT-ADMGT-004, RT-SRV-008, RT-COMP-004, RT-ADM-008).

**Control-plane answer path (Round 3, PB-04):** `GET /healthz`, `GET /readyz`, and `GET /admin/v1/health` answer from memory-resident state only; they never make a synchronous call to the engine or NVML. When the supervisor's cached engine view is stale, the response carries the cached value plus an explicit staleness timestamp instead of blocking. A GPU stall surfaces as `degraded` and gates new model loads and admission only (§2.4) — health surfaces and the management API stay responsive within NFR-P-005.

**Engine-startup error codes (Round 3, PB-05):** engine launch failures are classified distinctly — `OKK-ENG-BINARY-MISSING` (the engine image or a required DLL is absent/unloadable, raised by the control plane's pre-spawn probe without attempting the launch) vs `OKK-ENG-START-FAILED` (process spawned but failed initialization before handshake). Both are reported with remediation text through CLI/API even when no engine ever ran (RT-COMP-003/004).

### 5.2 Management HTTP API (loopback, separable binding — RT-ADMGT-005)

Prefix `/admin/v1`. Resource model (stable for automation):

```text
GET  /admin/v1/version | /health | /status
GET  /admin/v1/gpu                       # UUID, memory, temp, power, process telemetry — relayed from engine Snapshot (PB-03), freshness-stamped
GET/POST /admin/v1/models                # list / import(source-ref)
GET  /admin/v1/models/{name}/status
POST /admin/v1/models/{name}/load | unload
POST /admin/v1/aliases/{alias}           # switch alias (audited, RT-MOD-012)
POST /admin/v1/admission/dry-run         # returns Admission Result (requirements A.3 shape)
POST /admin/v1/admission/apply           # plan_id + digest; revalidation per RT-ADM-004/005
GET  /admin/v1/admission/plans          # recorded dry-run plans, newest first (PR-032, RT-ADM-008)
GET  /admin/v1/admission/plans/{id}     # plan + structured advisories, canonical rendering shared with okakictl (PM-03)
GET  /admin/v1/profiles | /profiles/{p}/allowlist   # versioned allowlist (RT-QI-004)
GET/POST /admin/v1/diagnostics/export
GET  /admin/v1/audit
DELETE /admin/v1/staging/{id}            # audited maintenance (RT-MOD-009)
```

Destructive or security-sensitive calls require an explicit `confirm` field (API), `--force` (CLI), or a modal confirmation (UI) (RT-ADMGT-003). All responses carry `X-Okaki-Correlation-Id`, the stable code (RT-ADMGT-004), and the certification watermark header `X-Okaki-Certification: certified | override | experimental` derived from the control plane's single compatibility decision (review PM-04).

**Status surface (Round 3, PB-07):** `GET /admin/v1/status` additionally carries the worker view consumed by `okakictl status` and the console/CLI header: engine **PID** (or `none`), current **VRAM holder**, **last-crash code**, **quarantine state** with reason and restart count, and snapshot freshness (EE-02 rendering requirement, completed here; §11.3).

### 5.3 Control-plane ↔ engine gRPC (internal)

Protobuf-defined streaming API (Appendix A). Services: `Lifecycle`, `Admission`, `Inference`, `Diagnostics`, `Health`.

- **D5:** loopback TCP on an ephemeral port; authentication by per-run instance token (control plane generates → passes on engine stdin → presents in every RPC metadata header). A process without the token cannot drive the engine (SEC-001 intent for the internal surface). Named-pipe transport is a documented future hardening, not first release.
- **Protocol handshake:** on connect, both sides exchange protocol `major.minor` plus capability bitmaps. Unknown major, missing required capability, or binary-version skew outside the compatibility policy → fail-closed with `OKK-CPV-0001` and a clear mixed-version message. The installer ships the matching trio atomically (one MSI). The handshake is a **boundary invariant**: control plane and runtime are separate binaries built by different toolchains (developer installs, separately-built backend adapters in Phase 3 — §15), and it remains required regardless of any process-boundary discussion — it must never be traded away as "integration overhead" (Round 3, PB-09).
- Inference streaming: client cancellation closes the gRPC stream → scheduler removes the request from queue/batch and resources are reclaimed within 2 s (RT-API-007, RT-SRV-009).

### 5.4 Model source references

`source_ref` grammar: `hf:<repo>@<revision>` | `url:<https-url>#<sha256>` | `local:<path>` (canonicalized inside approved roots — SEC-007). `@revision` is mandatory (immutable resolution — RT-MOD-001). `local:` imports skip download but run the same verification/registration path.

## 6. Memory Placement and Admission Design

### 6.1 Budget model (planner)

For each candidate placement (number of GPU-resident contiguous layers `g`), the planner computes:

```text
VRAM_required(g) =
    weights_gpu(g)                       # GGUF tensor table by layer index
  + kv_bytes(slots × context × kv_format)
  + activation_peak(slots, micro_batch, hidden, vocab)
  + backend_workspace(cublasLt plan set)
  + cuda_context_fixed                   # measured per GPU architecture, in matrix data
  + fragmentation_reserve                # documented constant fraction
  + safety_reserve = max(2 GiB, 10% × physical_vram) + external_committed
  + display_reserve                      # adaptive: observed display GPU usage, default documented

RAM_required(g) =
    weights_host(total − g)
  + pinned_staging_pool                  # fixed pool, sized by context/transfer shape
  + runtime_fixed
  + kv_overflow_headroom                 # only for CAPACITY-class placements
```

Search yields the largest feasible `g`; if `g = 0` still overflows RAM → `NOT_RUNNABLE` with the limiting resource and a safe remediation where one exists (RT-ADM-008, AC-006). Rejections and accepted plans emit **structured advisories** — `{suggestion_kind, field, target_value, expected_effect, kb_id}` — persisted in plan history, rendered by CLI/UI identically, and included in diagnostic bundles (review PM-03/EE-01). `FULL_GPU`, `GPU_RAM_HYBRID`, `CPU_RAM`, `NOT_RUNNABLE` are decided exactly as requirements §2.3 (RT-MEM-001..007; manual `g` validated by the same code path — RT-MEM-007). CPU-resident layers execute on AVX2/scalar CPU kernels; there is no implicit per-token weight H2D path (RT-MEM-002).

Profile behavior: `EXACT`/`PERFORMANCE`/`CAPACITY`/`BEST_EFFORT`/`MANUAL` constrain the search and the reported plan exactly per requirements §6.1. The planner never mutates model semantics; every permitted `BEST_EFFORT` delta is an allowlist entry and is materialized in the plan's `quality_changes` (RT-QI-*).

### 6.2 Plan digests and revalidation

`plan_digest = SHA-256(canonical-JSON(model_revision, runtime_profile, hardware_snapshot_digest, capability_matrix_revision, kv_format, slots, context_limit, micro_batch, backend_route))`. Apply-time revalidation re-hashes inputs and rejects on mismatch (RT-ADM-004/005/007); any listed input change invalidates stored plans (RT-ADM-007). Dry-run completes locally in ≤10 s for an indexed manifest (RT-ADM-001, NFR-P-007): the planner uses cached tensor-table summaries refreshed at registration; no file I/O beyond metadata reads.

The `canonical-JSON` encoding rules and the per-digest input-field tables are specified in `docs/canonical-json.md`; this section fixes only where the digest is computed and which inputs it covers.

### 6.3 Capability gate

Before any allocation, the planner verifies every op in the model graph resolves to a certified, profile-permitted row of the Backend Operation Capability Matrix (RT-OP-001..005, AC-008). Matrix rows are shipped data files (versioned), validated for schema completeness at load; matrix revision appears in every plan.

## 7. Serving, Batching, and Quality Enforcement

### 7.1 Scheduler

- Bounded queue (default 128 — RT-SRV-004/005; configured range enforced at parse time), FIFO within priority class with aging so the oldest wait is never starved (RT-SRV-007, AC-010).
- Queue-wait timeout default 30 s (RT-SRV-006); expired → structured timeout error.
- On admission to a batch, the request's KV block reservation is atomic or the request stays queued; no partial state.
- When no slot can be admitted, the control plane receives a load estimate and converts it to 429 + `Retry-After` (RT-SRV-008/012).
- Slot/context/format/route change ⇒ scheduler rejects new work until a new admission applies (RT-SRV-010, RT-ADM-007).
- Cancellation (stream close, timeout) removes from queue or batch; block release within 2 s (RT-SRV-009, verified by test).

### 7.2 Continuous batching loop

The engine runs a step loop: `compose_batch(active slots ∪ ready queue) → forward(GPU layers; CPU layers overlapped via pinned staging + dedicated copy stream) → sample → stream token deltas out via gRPC`. CPU-layer forward for hybrid plans overlaps activation transfers on a copy stream; weights are never moved per token (RT-MEM-002). Token deltas are streamed with per-request correlation IDs; backpressure is protocol-independent until SSE/JSON formatting at the control plane (RT-SRV-012).

### 7.3 Templates, tokenizer, and grammar

- Chat templates are rendered by a **bounded Jinja-subset** engine inside the runtime core. The supported subset is a documented, versioned specification.
- **Fail-closed templates:** at registration, every certified model's chat template is parsed against the subset; any unsupported construct fails registration with a specific error rather than executing a lossy approximation. A chat-template support matrix (construct × model-family) ships as data and is surfaced in the web console and CLI. Template rendering fidelity is part of the conformance vector suite; `chat_template_digest` binds plans and certification profiles (requirements §13.1 shape).
- **Bounded pre-tokenizer subset:** okaki implements a bounded pre-tokenizer subset per tokenizer family, stated here with the same force as the Jinja subset and shipped as data beside `schema/templates/jinja-subset.yaml`. At load the model's **actual** `tokenizer.ggml.pre` regex is checked against that subset — the chat-template gate precedent — never trusted from the family name (§16 OD-11).
- **Fail-closed tokenizer:** a model whose pre-tokenizer exceeds the subset is refused at registration (§8 step 4 VERIFY), not at first use. An unimplemented `tokenizer.ggml.pre` name, or one outside the subset, fails with the registered code `OKK-TKN-UNSUPPORTED`; there is no byte-level fallback split. The checked pre-tokenizer identity is part of the tokenizer identity recorded at REGISTER (RT-MOD-006/011).
- **Merge application (BPE):** one element of `tokenizer.ggml.merges` is two vocabulary strings joined by exactly one ASCII space (0x20), split at the **first** 0x20, with no escaping, trimming, or other normalisation (§16 OD-10; de-facto observation `gguf-spec-merges-element`). Array order is merge precedence (index 0 highest). Within each pre-tokenised piece the table is applied **iteratively** — repeatedly merge the lowest-index applicable adjacent pair until no rule fires — and never crosses pre-token boundaries. The whole table is **validated at load** and refused fail-closed: element-shape malformations fail with `OKK-TKN-MALFORMED`; a table rejected by semantic validation (unresolvable piece, duplicated pair, or a merge result whose `token_type` is `control`/`unused`) fails with `OKK-TKN-MERGE-DEPENDENT`. After the fixpoint, a residual piece with no vocabulary entry fails the encode with a registered code — there is **no byte-split fallback**. Token ids are a pure function of the file bytes and this algorithm (no hash-order, locale, or clock dependence). The SentencePiece path (`tokenizer.ggml.scores`) consumes scores, not merges, and is unaffected.
- Grammar/JSON-Schema constraints compile to constrained-decoding state machines before the first token; compile failure or unsupported constraint → rejection before generation (RT-API-008).
- Token counting for admission estimates uses the loaded tokenizer metadata; estimates carry documented error bars. The error bars characterise the admission-estimate accuracy of the **supported** families only — they are not a licence for an out-of-subset tokenization path (§16 OD-11).

### 7.4 Quality-integrity enforcement

All RT-QI-* prohibitions are hardcoded invariants in the plan/apply pipeline (not configuration): model substitution, layer omission, expert reduction, top-k/router changes are structurally absent from the allowlist data model (RT-QI-005/009). `BEST_EFFORT` responses carry `effective_runtime_profile` + `fallback_decisions` metadata and write a full audit record (RT-QI-007/008). A `BEST_EFFORT` request whose proposed changes lack request-level or policy-level authorization is rejected before generation (RT-QI-006/009).

## 8. Model Acquisition and Registration

Pipeline states: `RESOLVE → PRECHECK → STAGING → VERIFY → REGISTER → READY` with `FAILED(RESUMEABLE) | FAILED(REMOVABLE)` terminal branches (RT-MOD-003/004/008).

1. **RESOLVE:** source-ref → immutable revision (RT-MOD-001).
2. **PRECHECK:** expected size vs free capacity, format support, declared license metadata, auth requirements; gated models require explicit operator acceptance (console modal / CLI acknowledgment, recorded in the audit log) **plus** credentials supplied interactively or via environment variable only — the management API may additionally accept a **request-time-only bearer token for one acquisition** that is never stored (review PM-01); config parsing rejects key names matching a credential pattern. Credentials are **never written to config, logs, manifests, or bundles** and never echoed in any command output (RT-MOD-002/010, SEC-005).
3. **STAGING:** content-addressed directory invisible to model listing; range-request resume verified at verified boundaries (RT-MOD-004); age-limited, discoverable, removable via audited maintenance (RT-MOD-009).
4. **VERIFY:** SHA-256 (or stronger approved digest) of every file (RT-MOD-005); GGUF structural lint (bounded parsing — SEC-006), template capability check (§7.3), and pre-tokenizer subset check (§7.3, §16 OD-11): the model's actual `tokenizer.ggml.pre` regex is checked against the documented subset here, and a model outside it is refused with `OKK-TKN-UNSUPPORTED` at registration, never at first use. The merge table is validated here against the pinned element encoding (§7.3, §16 OD-10), and a table that is malformed or ambiguous is refused at registration rather than at first encode. Per OD-7 the control-plane lint is a **minimal bounded header/tensor-table read** covering the SEC-006 geometry surface only; the full parse, metadata extraction, and template parsing stay in the engine (§3.2 `loader`), which reports the summary consumed at REGISTER.
5. **REGISTER:** single atomic commit point (SQLite transaction + filesystem directory rename): files, digests, tokenizer identity, chat-template identity, license metadata, acquisition time, tool version (RT-MOD-006/011, AC-011). A crash anywhere before REGISTER can never expose a `READY` partial model.
6. All load/unload/alias/delete operations audited (RT-MOD-012).

`trust_remote_code`-equivalent execution does not exist in the codebase (RT-MOD-007): there is no dynamic plugin/Python execution path for model artifacts at all.

## 9. Security Design

| Surface | Exposure | Authn | Notes |
|---|---|---|---|
| Inference API | 127.0.0.1 only | None (loopback default) | Non-loopback bind fails closed for certified profiles (SEC-001/002) |
| Management API | 127.0.0.1, separate bind configurable | None (loopback default); confirm semantics on destructive ops | Future network-policy separation hook (RT-ADMGT-005) |
| Engine gRPC | 127.0.0.1 ephemeral | Instance token metadata | Non-loopback bind impossible by construction (bind literal) |
| Web console | Same-origin static assets over management bind | Inherits management boundary | No cookies; token-free on loopback |

Certified-profile enforcement (SEC-001..004):

- Configuration parse rejects any bind address that is not loopback → startup abort with remediation (`OKK-SEC-0101`).
- Experimental non-loopback (first release, uncertified): requires an explicit `experimental_enable` flag **plus** configured authentication, TLS, origin policy, rate limiting, management-plane separation, and audit logging; any missing element fails closed (SEC-004). All such runs are watermarked `UNCERTIFIED_EXPERIMENTAL` in startup banner, `/status`, diagnostics, and bundles (SEC-003).

Hardened inputs (SEC-006/007):

- GGUF parsing runs with pre-declared allocation ceilings derived from file size, integer-overflow-checked tensor geometry validation, and per-field limits; malformed metadata cannot trigger unbounded allocation.
- Model and staging paths are resolved with Windows path canonicalization and must remain inside approved roots; archive extraction rejects `..`, drive-absolute, device, alternate-data-stream, and reparse-point (symlink/junction) escapes.
- Redaction is applied at the logging sink layer (allowlist fields, not denylist) and re-scanned at bundle assembly; a secret-scan test runs on bundle fixtures (SEC-005, OBS-004).

Audit (SEC-008): append-only SQLite table `(seq, ts, actor, operation, target, result, correlation_id, payload_digest, prev_hash)`; the per-entry hash chain (`prev_hash`) ships in the first release schema to make tamper evidence migration-free; independent verification tooling and periodic published chain digests are a P1 follow-on (review EE-05). Actors are `local-user:<sid>`, `api:<bind>`, `system`.

## 10. Reliability and Failure Design

### 10.1 Failure-mode table

| Failure | Detection | Recovery | User-visible effect |
|---|---|---|---|
| Engine process crash | Supervisor heartbeat loss | Structured error to in-flight requests; supervisor restarts engine per policy (§10.2); no request marked successful | `OKK-ENG-CRASH` per-request error; health `degraded→healthy` on recovery (AC-013) |
| Engine image/DLL missing or unloadable (dev install, broken update, pending reboot) | Control-plane pre-spawn probe (image present, loadable imports); immediate spawn failure | `OKK-ENG-BINARY-MISSING` raised by the control plane itself with remediation (reinstall/verify MSI, complete pending reboot) — **no process launch attempted**, and not counted in the restart budget (§10.2) | `/readyz` `not_ready`; CLI/API report with remediation while the control plane stays fully live (RT-COMP-003/004, PB-05) |
| Boot race / pending-reboot window blocks engine launch | Supervisor boot deadline (§10.2) elapses without handshake | Report `OKK-BOOT-RACE` with boot-status detail; retry accounting deferred past the deadline, then normal policy (§10.2) | `/readyz` `not_ready` with reason; health/CLI still answer within NFR-P-005 (PB-04) |
| CUDA unrecoverable error / GPU Xid-class event | Backend error translation + NVML event | Error classified: `soft` (recoverable by context re-creation) vs `hardware` (quarantine); hardware → engine enters `DEGRADED`, restarts throttled/quarantined, runbook shown (§10.2) | Distinct codes `OKK-BE-*` with route names; `/readyz` degraded |
| CUDA OOM at load | Allocation failure in load path | Load aborted, plan rejected with limiting resource + remediation; no partial residency leaked | `OKK-MEM-OOM-LOAD`, plan advisory |
| CUDA OOM during generation (long context growth) | Block allocator pre-check per step | Longest eligible victim request fails cleanly with stable error; others unaffected | `OKK-MEM-OOM-RUN`, correlation ID |
| Driver update while running | Version check at startup + NVML query drift | Engine re-validates on first use after drift; mismatch → `COMPAT_FAIL_CLOSED` until restart; model load disabled, control plane live | `OKK-COMP-0201` + remediation (reboot/verify) |
| Windows session/topology change on display-shared GPU (lock/unlock, RDP, monitor change) | WTS session + display-topology notifications; delta-check of measured display VRAM vs modeled display reserve | If delta exceeds threshold: engine enters `DEGRADED`, new model loads require fresh admission, running requests unaffected; reserve remains operator-tunable (RT-MEM-005). P1 behavior policy pending certified testing (review EE-03) | `OKK-GPU-RESERVE` degraded banner + remediation (free display VRAM / raise reserve) |
| Disk full during download/acquisition | Free-space precheck + write error handling | Acquisition fails to removable staging record; resume later | `OKK-MOD-DISKFULL` |
| Registry corruption | SQLite integrity check at open + WAL recovery | Automatic WAL replay; unrecoverable → read-only mode with diagnostics; maintenance runbook | `OKK-REG-CORRUPT`, control plane still serves health/CLI |
| Client cancellation mid-stream | gRPC/HTTP stream close | Removal within 2 s; KV blocks reclaimed (RT-SRV-009) | n/a |
| Engine hang (watchdog) | Supervisor heartbeat RPC timeout | Treated as crash: terminate, structured errors, restart policy | `OKK-ENG-HANG` |
| Thermal/power breach | NVML monitor thread vs. documented policy | Engine throttles → `DEGRADED` with `OKK-GPU-THERMAL`; clears automatically | degraded banner in UI/CLI |

### 10.2 Supervisor restart policy

- **Soft faults** (transient backend errors, watchdog): automatic restart with exponential backoff (1 s → 2 → 4 → … capped), restart budget `N` per 15-minute window (configurable, default 3).
- **Boot-window exclusion:** engine start attempts inside the control-plane boot deadline (configurable, default 60 s from service start) — pending-reboot servicing, boot races with driver readiness — are classified `OKK-BOOT-RACE` and do **not** consume the restart budget; when the deadline expires, normal accounting resumes (Round 3, PB-04/PB-05). A machine rebooted for servicing must not self-quarantine before an operator can see why.
- **Quarantine:** exhausting the budget, or any hardware-class error, places the engine in quarantine: no automatic restart; health `degraded`; management API offers `admin/v1/engine/reset` (audited, requires confirmation) after the documented remediation. This prevents restart storms that mask degrading hardware (review TF-03, EE-02).
- **Idle-crash escalation:** `k` or more restarts while the engine is idle with no request activity escalate to quarantine even when errors classify `soft` — an engine that cannot sit idle is not healthy (review TF-03 comment on EE-02).
- Restart never auto-resumes in-flight requests; every affected request receives its structured error and clients retry explicitly (RT-COMP-007, NFR-R-010).
- Every state transition, restart, and quarantine event emits a metrics counter and a stable event code (OBS-001).

### 10.3 Endurance-supporting design

The 8-hour and 100-cycle requirements (NFR-R-*) are supported structurally by: paged KV blocks freed on slot close with an ownership audit; GGUF mmap handles closed on unload; cuBLASLt plans cached in a bounded map keyed per RT-BE-009 (evict + recreate on miss); worker restart path exercised in weekly soak CI. Leak regression uses repeated load/unload load-test fixtures with VRAM/RAM slope assertions (NFR-R-005, NFR-R-009, AC-014).

### 10.4 Install, upgrade, and shutdown lifecycle

- **Single startup lock:** `okakid` holds an installation-scoped named system mutex for the whole of its run; a second instance fails immediately with `OKK-SVC-0102` instead of creating a second supervisor (RT-SVC-001).
- **Worker lease and orphan reaping:** the supervisor records a lease (engine PID + process start time) for every engine it spawns. At startup, after taking the lock, it enumerates same-version engine processes and terminates any not covered by a lease it owns — engines left behind by an unclean control-plane exit are reaped before they double-charge VRAM or skew worker metrics (RT-MEM-003, OBS-001, §2.2). Reaped processes go through the normal terminate path, never the crash classification.
- **Shutdown order:** the STOP control code runs the gate in order `okaki-engine` → `okakid`: `okakid` accepts STOP and enters `STOP_PENDING`, signals graceful engine shutdown, waits for engine termination within the documented grace window (beyond it: force-kill, audited), and only then exits. The engine never initiates shutdown itself (roles per §2.1).
- **Upgrade and uninstall:** the MSI stops the service — and therefore follows the shutdown order — before replacing the binary trio, so replacement never races a process holding model memory or files. Mixed-version windows are impossible by construction; the §5.3 handshake remains the guard for developer installs.

## 11. Observability Design

### 11.1 Metrics

Prometheus text exposition at `GET /metrics` (loopback). Metric set covers OBS-001 completely: request counts/errors by code; TTFT and inter-token latency histograms (buckets aligned to certification percentiles); decode throughput; queue depth/wait histogram; active slots; batch size distribution; cancellation/timeout/overload counters; model state gauges labeled by `model_alias` **and** `model_revision` (OBS-002); VRAM/RAM gauges; GPU utilization/temperature/power (relayed from the engine's NVML source — the control plane never samples NVML itself, PB-03); worker restart/quarantine counters. GPU-derived gauges come from the supervisor's snapshot cache and keep serving freshness-stamped last-known-good values when the engine is stalled or dead. Default scrape interval adds ≤3% to median decode time by keeping hot-path counters as per-core atomics flushed asynchronously (NFR-P-006, verified by dedicated test).

### 11.2 Logs and event codes

Structured JSON logs: `ts` (ISO-8601 with offset, UTC canonical — OBS-006), `severity`, `component`, `event_code` (`OKK-*` from the registry, §5.1), `correlation_id`, `message`, typed fields. Hot-path token events do not exist; per-step summaries only.

### 11.3 Diagnostic bundle

`okakictl diag export` / management API produce a bounded (`max_size`, `window`, both documented) ZIP (OBS-004/005):

- versions + compatibility decision + compatibility matrix revision;
- hardware fingerprint (GPU UUID redacted-or-hashed per requirements §13.1 convention);
- backend operation routes (from `diag-routes`), runtime profile, effective fallbacks;
- configuration with allowlist-field redaction (SEC-005);
- recent structured errors + engine event history (from control-plane cache, **works with a dead engine** — cached snapshots are marked with their freshness timestamp, review EE-01);
- bounded metrics window; certification watermark (override / experimental / certified);
- loaded-module inventory for both processes (image path, build-id / PDB GUID+age digest) and, when available, Windows Error Reporting bucket data (problem signature, faulting module), so support can pin the exact build and the faulting module of a crash without shipping symbols to the customer (Round 3, PB-08).

Bundle building never calls inference paths and aborts to a minimal manifest + error list if any section exceeds its budget.

## 12. Configuration Design

- File: `%ProgramData%\Okaki\config.toml`, strict schema, unknown keys rejected; validated at parse; invalid config = fail-closed startup with a line/coded message.
- CLI presets (`okakictl config preset <name>`) are sugar: applying a preset expands into explicit TOML values; `config show` always prints expanded values with source markers (defaults/preset/file/env), and presets are versioned data files (review PM-02).
- Runtime-tunable subset (queue capacity within documented range, timeouts, safety reserve increases — RT-MEM-005, RT-SRV-005/006) applies via management API; changes affecting admission invalidate plans (RT-ADM-007) and re-admit new work (RT-SRV-010).
- The **expanded values** of a preset — never its name — participate in the admission snapshot digest, so a preset revision invalidates prior plans through the normal RT-ADM-007 path (review EE-02/PM-02).
- Secrets (gated-model tokens) via environment variables or interactive prompt only; DPAPI-protected handles are a roadmap option; never in TOML (SEC-005).

## 13. Performance Design Notes (NFR mapping)

| NFR | Design mechanism |
|---|---|
| NFR-P-001/005 (CLI 200 ms / 10 s) | CLI is a direct loopback HTTP client with connection reuse; no model-side work in control ops |
| NFR-P-002/003/004 | Benchmark harness (`perf/` suite) emits raw per-run JSON + percentile method; profiles follow requirements §13.1 shape; runner env guards reject throttling/override/background-load runs (NFR-P-008/009) |
| NFR-P-006 (≤3% monitoring) | Per-core atomic counters, async flush, no locks on token path |
| NFR-P-007 (admission ≤10 s) | Registration-time tensor summary cache; planner is closed-form arithmetic + matrix lookups |
| Decode TPS gates | cuBLASLt algorithm heuristics with per-key cache (RT-BE-009/010); paged KV to cap fragmentation; continuous batching with per-slot metadata kernels |
| Hybrid mode gate (≥8 tok/s) | CPU layers execute AVX2 kernels; activation overlap on copy stream; hybrid plans report offloaded-layer count (RT-MEM-006, §13.2 additional gate) |

## 14. Build, Repository, and Test Strategy

### 14.1 Repository layout

```text
apps/okakid, apps/okakictl, apps/okaki-web   # Rust crates (cargo workspace)
engine/                                      # C++20, CMake, vcpkg manifest mode
engine/core      engine/backend/cuda        engine/proto
proto/                # shared protobuf schema (single source of truth)
schema/               # errors.yaml, compatibility.yaml, capability/*.yaml, templates/
docs/api/             # compatibility profiles (RT-API-004)
perf/                 # benchmark harness + certification profile runner
tests/conformance/    # GGUF/tokenizer/template vector suite
third_party/          # approved vendored sources with Runtime Library Records
```

- gRPC codegen runs in both toolchains from `proto/`; CI fails if generated descriptors mismatch (single schema, TF-01 companion).
- Rust: `cargo fmt`/`clippy`/`cargo deny`/`cargo sbom`; C++: MSVC `/W4 /permissive-`, clang-tidy, vcpkg artifact SBOM (OSS-002/007).

### 14.2 Test strategy (maps to requirements §20)

| Layer | Content |
|---|---|
| Unit | planner math, scheduler fairness/aging, template subset parser, GGUF bounded parser |
| Integration (loopback) | API⇄gRPC⇄engine happy/negative paths, cancellation ≤2 s, overload mapping, confirm semantics |
| Conformance | OpenAI/Anthropic profile suites; GGUF/tokenizer/template vectors; CLI/API/UI parity matrix |
| Fault injection | kill/hang engine, driver-version spoof, disk-full staging, OOM injection (AC-013 and §20 matrix) |
| Numerical | per-op tolerance tests vs. reference vectors (RT-OP-007 regression hook) |
| Performance/endurance | self-hosted certified RTX 3090 Windows runner; 8-hour soak nightly; 100-cycle lifecycle (AC-015/AC-014) |
| Security | config-negative bind tests, path/archive traversal corpus, secret-scan on bundle fixtures |
| Support docs | CI link-completeness check: every emitted `OKK-*` code resolves to a `docs/errors.yaml` entry **and** a runbook section; runbook library under `docs/runbooks/` (quarantine, COMPAT_FAIL_CLOSED, thermal/reserve drift, binary-missing) seeded before feature freeze (Round 3, PB-10) |

Certified-hardware CI is the evidence source for REL-* artifacts; results carry environment fingerprint (REL-001).

## 15. Extension Points and Roadmap Fit

- **Portable backend (P1):** the `BackendAdapter` boundary plus shipped-per-backend capability matrix files give the ONNX Runtime / Windows ML evaluation (RT-PORT-*) an adapter without touching Runtime Core semantics (RT-PORT-002/004). Feature disclosure before execution is the same registry that powers grammar/tool-call feature checks (RT-PORT-005).
- **Multi-GPU (P1/P2):** device UUID is present on plans, contexts, metrics labels, and NVML sources from day one; no cross-device collective exists; inventory/discovery extension can be added without public-semantics changes (RT-MGPU-002/003, AC-017-style interface test).
- **Worker fan-out (Phase 3):** supervisor already models N workers; scheduling assignment of instances to devices is a control-plane policy change only.

- **Operations documentation (planned):** the error-code registry (§5.1) and the runbook library (`docs/runbooks/`, one entry per user-visible failure class) are first-release deliverables with CI-enforced coverage (§14.2), not ad-hoc prose (Round 3, PB-10).
- **Process boundary (settled):** the two-binary split of §2.1 is the adjudicated baseline — full merge rejected with recorded rationale and single-binary role re-exec deferred behind gates G1…G6 (`docs/design-review.md` PB-01, §16 OD-6); re-proposing a merged core requires a requirements change first (requirements §3.1 "Worker Processes", RT-COMP-006/007).

## 16. Open Design Decisions

| ID | Question | Current position | Resolution path |
|---|---|---|---|
| OD-1 | Leptos vs Dioxus for web console | **Resolved (Leptos CSR, OKK-DEC-20261225-01, 2026-12-25):** Leptos CSR built with Trunk, static assets embedded in okakid and served same-origin (design §2.1); fine-grained signals for status polling. Dioxus (Apache-2.0) rejected: virtual-DOM diffing is coarser than needed for a read-mostly console. Evidence: docs/references/od-1-spike.md (PR-069/#81). Final confirmation at PR-070 merge. | Console scaffold PR-070; parity suite PR-074 |
| OD-2 | Grammar language superset (GBNF-like vs JSON-Schema-first) | **Resolved (JSON-Schema-first, owner decision, 2026-12-20; OKK-DEC-20261220-03, PR-048/#205):** constrained decode uses a JSON-Schema-first acceptance machine compiled before the first token; unsupported constructs (`$ref`, `anyOf`/`oneOf`, `patternProperties`) fail closed at compile time with `OKK-SRV-CONSTRAINT-REJECTED`. A GBNF-like general grammar is admitted only on measured demand as a new OD. | ARC-005-style gate for constraint-kernel work remains the path for any later superset extension |
| OD-3 | cuDNN attention as a second GEMM-class provider | Out of certified baseline (requirements §2.2 names CUDA+cuBLASLt) | P1 evaluation; vendor-first per ARC-002 |
| OD-4 | DPAPI token storage | Deferred; env/interactive only | Security review; SEC-005 compatible |
| OD-5 | Named-pipe internal transport | Deferred (gRPC over loopback TCP + token) | Threat review before first release sign-off |
| OD-6 | Single-binary role re-exec (`okaki.exe --role=control\|engine`, processes remain two) | **Deferred (D-3):** not adopted for first release; not recommended for Phase 2 absent an operational benefit beyond the two refuted user claims (PB-01, EE position) | Re-evaluate only after a time-boxed, evidence-backed spike passes **all** gates G1…G6 recorded in `docs/design-review.md` PB-01; failure of G3 bars full merge permanently |
| OD-7 | GGUF structural lint and metadata extraction: engine-only parse, control-plane parse, or a split (§3.2 vs §8 step 4 — issue #112) | **Resolved (split — owner decision, 2026-12-07):** the engine (§3.2 `loader`) owns the full parse, metadata extraction, tokenizer load, and template parsing, and computes `chat_template_digest` at parse time so the digest is reproducible from the file alone; the control plane performs only a **minimal bounded header/tensor-table read** for the §8 step 4 VERIFY lint and never parses tensor data or metadata KV payloads. The registration-time summary cache is owned by the control plane (`registry`, §3.1) and stores the engine-reported summary. | No `proto/` change for M3: PR-024a stays proto-free and the summary reaches the control plane on the existing load/status path. A dedicated model-metadata RPC is added only if M8 acquisition wiring requires it, regenerating the descriptor inventory in the same PR. A second full parser in the control plane (the rejected alternative) doubles the SEC-006 surface and is barred by the fail-closed principle. |
| OD-8 | Which GGUF tensor `type` codes the loader accepts, and whether a code upstream has since **removed** is rejected at tensor-table parse time instead of accepted up to the documented upper bound (issue #129) | **Resolved (B — removed IDs only, owner decision, 2026-12-07):** `parse_tensor_table` rejects a tensor declaring one of the eight codes upstream has left unassigned (4, 5, 31–33, 36–38 at the pinned revision) instead of accepting it up to `kMaxGgufTensorType` and failing later where no block geometry exists. The **accepted set is deliberately not pinned**: `kMaxGgufTensorType = 43` stays a ceiling, not a membership test. | The reference (`docs/references/gguf-spec.md`, observation record `gguf-spec-type-codes`) states its type enum mirrors a header that "gains new values over time"; an allowlist would therefore reject a valid model the moment upstream adds a type — an availability regression, not a fail-closed win. Rejecting removed IDs only keeps the list rare and stable, and rejects at the trust boundary. Surfaces as `OKK-MDL-GGUF-MALFORMED` (whose registry explanation already names the type field), so no new error code and no codegen change. **Refresh rule: re-derived by review, never by test** — vendoring the upstream header for comparison is barred by REF-002/REF-003, so the table is re-derived when the reference record is re-reviewed and the diff recorded in `docs/development-plan.md` §12; the table, not the code, is the gate. Parser change and tests land in the hardening task (#124 / PR-023b-2). |
| OD-9 | Which SHA-256 provider `okaki-engine` uses for `chat_template_digest`, given OD-7 assigns the computation to the engine and §7's library table lists crypto only on the control-plane row (issue #156) | **Resolved (A — first-party SHA-256 in `okaki_core`, owner decision, 2026-12-10):** the engine carries its own SHA-256 implementation in `okaki_core` and computes the digest at parse time exactly as OD-7 requires. `engine/vcpkg.json` is unchanged, so the engine's third-party surface, its Runtime Library Records, and §7's library table are all unchanged. | Chosen over an approved C++ crypto library through vcpkg (Botan or OpenSSL), which would add a runtime dependency to a fail-closed binary and pull in OSS-004/005/006 records plus a license review for one hash, and over computing the digest in the control plane with the already-bundled RustCrypto `sha2`, which would move the computation off the owner OD-7 named and put a digest input on the control-plane side of the boundary OD-7 drew. SHA-256 is a fixed published algorithm, so a first-party implementation is checkable against known-answer vectors instead of resting on vendor trust; the unit test carries published FIPS 180-4 / NIST vectors. Requirements §13.1 pins the algorithm (`chat_template_digest: sha256`), not the provider, so no normative text changes. This also sets the precedent for the §8 step 4 VERIFY file digests (RT-MOD-005). |
| OD-10 | How one element of `tokenizer.ggml.merges` encodes a merge, and in what order merges apply — the GGUF reference at the pinned revision defines the key but not its element (issue #157) | **Resolved (B — de-facto string-pair form with fail-closed validation, owner decision, 2026-12-13):** one element of `tokenizer.ggml.merges` is two pieces exactly as they appear in `tokenizer.ggml.tokens`, joined by exactly one ASCII space (0x20); the **first** 0x20 is the separator and no escaping, unescaping, trimming, or other normalisation is performed. Array order is merge precedence (index 0 highest). Within each pre-tokenised piece the table is applied **iteratively**: repeatedly merge the lowest-index applicable adjacent pair until no rule fires, never crossing pre-token boundaries. The whole table is **validated at load** and refused fail-closed: an element that is not a string, is empty, lacks a separator, carries more than one separator, or has an empty piece fails with `OKK-TKN-MALFORMED`; a table with a piece that does not resolve to exactly one vocabulary entry, a duplicated pair, or a merge result whose `token_type` is `control`/`unused` fails with `OKK-TKN-MERGE-DEPENDENT`. After the fixpoint, a residual piece with no vocabulary entry fails the encode with a registered code — **no byte-split fallback**. Token ids are a pure function of the file bytes and this algorithm (no hash-order, locale, or clock dependence). This applies to the BPE path; the SentencePiece path (`tokenizer.ggml.scores`) is unaffected. | Chosen over A (staying merge-agnostic — safety then comes from refusing the whole table, but validation plus fail-closed encode is strictly more capable and no less deterministic) and over C (no writer emits an encoding declaration, so C would degrade to A in practice). The element form is pinned as a **de-facto observation, not an upstream spec**: the reference disclaims family standardisation, so the form and its sources are recorded in `docs/references/gguf-spec.md`, observation `gguf-spec-merges-element`, under the same refresh rule — re-derived by review, never by test. `OKK-TKN-MERGE-DEPENDENT` narrows to "merge table present but rejected by validation" and `OKK-TKN-MALFORMED` extends to element-shape malformations (owner sub-answers: reuse both codes, no new code). Scope of #37 / PR-025b is unchanged: "tokenizer vectors green" still means BPE green; the merge application and the load-time validation land with #160. |
| OD-11 | Which pre-tokenizer rule sets the tokenizer implements, how a model's `tokenizer.ggml.pre` is validated against them, and whether a model outside the implemented set is refused or split byte-level (issue #162) | **Resolved (bounded subset, checked at load — owner decision, 2026-12-10):** okaki implements a **bounded pre-tokenizer subset** per tokenizer family, stated in §7.3 with the same force as the Jinja chat-template subset. The model's **actual** `tokenizer.ggml.pre` regex is checked against that subset **at load** — the chat-template gate precedent — never trusted from the family name. A model whose pre-tokenizer exceeds the subset is **refused at registration** (§8 step 4 VERIFY), not at first use: an unimplemented `tokenizer.ggml.pre` name, or one outside the subset, fails with the registered code `OKK-TKN-UNSUPPORTED`, and there is **no byte-level fallback split**. §7.3's documented error bars therefore characterise only the admission-estimate error of the supported families, not an out-of-subset path. The checked pre-tokenizer identity is part of the tokenizer identity recorded at REGISTER and carried by the READY manifest (RT-MOD-006/011). | The encode layer slices of #37 / PR-025b are unblocked; the subset data file and the load-time regex check land with them. |
| OD-12 | How the engine receives the admitted model's GGUF at load time: extend `LoadRequest` with a model locator, add a separate provisioning RPC, or have the control plane deliver the file out-of-band (issue #188; 0.0.11 — OD-1 resolved to Leptos CSR (OKK-DEC-20261225-01), evidence in docs/references/od-1-spike.md, issue #81) | **Resolved (A — `LoadRequest` extension, owner decision, 2026-12-18):** `LoadRequest` carries the model locator as a **registry ID plus the file SHA-256 digest** (not a raw path). The control plane resolves the ID to a registry file and passes the absolute path plus digest on the same call; the engine opens the file, verifies the digest before mapping (§8 VERIFY precedent), and rejects a mismatch fail-closed with a registered error code. A `LoadRequest` missing the locator fields while the engine is in a generation-capable state fails closed rather than silently falling back. | Chosen over B (a separate `ProvisionModel` RPC splits one admission's two halves across calls and enlarges the public surface for no separation benefit today) and over C (an out-of-band delivery channel is a design-level change requiring a new channel design, and duplicates the digest verification §8 already performs at VERIFY). The digest-carrying locator keeps the engine's trust boundary identical to the plan-digest revalidation already on Load (RT-ADM-004..006) and satisfies RT-COMP-007/RT-MEM-001 without a second trust hop. The proto change regenerates the descriptor inventory in the same PR; any new error code lands in `schema/errors.yaml` with codegen in the same PR. |

## 17. Requirements Traceability (summary)

| Requirement family | Design section(s) |
|---|---|
| DOC-* | Document governance of this file + `docs/errors.yaml`, matrix revisions, change history |
| ARC-001..006 | §3.3, §4, §4.1, §4.2 |
| RT-BE-* | §3.2 (`gpu/init`, `backend`), §2.3, §10.1, §13 |
| RT-OP-* | §3.2 (`diag-routes`), §6.3, §14.2 numerical |
| RT-MEM-* / RT-ADM-* | §6, §5.2 (dry-run/apply), §10.1 OOM rows |
| RT-QI-* | §6.1, §7.4, §5.2 allowlist API |
| RT-SRV-* | §7.1, §7.2, §5.1 error mapping, §11.1 |
| RT-MOD-* | §8, §5.4, §9 |
| RT-API-* | §5.1, §7.3 (grammar), §3.1 `api-infer` |
| RT-ADMGT-* | §5.2, §2.1 (CLI/UI as API clients), §14.2 parity |
| SEC-* | §9, §12 (secrets) |
| RT-COMP-* | §2.3, §10.1 driver/compat rows, §16 (no overrides in prod evidence) |
| OBS-* | §11, §5.1 registry |
| NFR-P-* | §13, §14.2 |
| NFR-R-* | §10, §10.3, §14.2 soak |
| RT-PORT-* / RT-MGPU-* | §3.3, §15 |
| REF-*/OSS-* | §4.1, §4.2, §14.1 |
| REL-* | §14.2 evidence, §11.3 bundles, §5.1 registry versioning |
| PB-* (unified-view adjudication, `docs/design-review.md` Round 3) | §2.1–§2.4, §3.1, §3.2, §4.1, §5.1–§5.3, §10.1, §10.2, §10.4, §11.1, §11.3, §14.2, §15, §16 (OD-6), App. A |

## Appendix A. Engine gRPC service sketches (normative shape)

```proto
syntax = "proto3";
package okaki.engine.v1;

service Lifecycle {
  rpc Handshake(HandshakeRequest) returns (HandshakeResponse);      // proto major.minor, capability bitmap, build version
  rpc Load(LoadRequest) returns (LoadResponse);                     // plan_id + digest; model locator (registry ID + SHA-256) per OD-12; digest mismatch → PLAN_STALE
  rpc Unload(UnloadRequest) returns (UnloadResponse);
}

service Admission {
  rpc DryRun(AdmissionRequest) returns (AdmissionResult);           // shape = requirements Appendix A.3
  rpc Apply(ApplyRequest) returns (ApplyResult);                    // revalidates hardware snapshot (RT-ADM-004)
}

service Inference {
  rpc GenerateStream(GenerateRequest) returns (stream GenerateDelta); // cancellation closes the stream (RT-API-007)
}

service Diagnostics {
  rpc Health(HealthRequest) returns (EngineHealth);                 // state, compat decision, routes, NVML snapshot, watermark
  rpc Snapshot(SnapshotRequest) returns (EngineSnapshot);           // sole GPU/NVML state path to the control plane (PB-03); cached by supervisor for offline bundles (OBS-005)
}
```

## Appendix B. Candidate references (all subject to REF-004…REF-006; no license conclusions here)

| Candidate | Use | Reference Record status |
|---|---|---|
| GGUF file-format specification | Loader/tokenizer independent implementation | To be recorded |
| llama.cpp / ggml | Concept study, conformance vectors | To be recorded |
| OpenAI / Anthropic API specifications + conformance clients | Compatibility profiles | To be recorded |
| Leptos / Dioxus / Trunk | Web console framework | To be recorded (OD-1) |
| axum / tokio / tonic / rusqlite / RustCrypto / gRPC / protobuf | Control-plane & CLI dependencies | To be recorded as Runtime Library Records (OSS-004) |
| Jinja specification (subset) | Chat-template subset definition | To be recorded |

## Appendix C. Review-driven change log

Applied from `docs/design-review.md` (v0.0.1 → v0.0.2):

| Finding | Design location(s) |
|---|---|
| TF-01 | §5.3 handshake, Appendix A `Handshake`, §14.1 schema-drift CI, §11.3 version pair in bundles |
| TF-02 | §7.3 fail-closed templates, template support matrix, `chat_template_digest` binding |
| TF-03 | §2.4 DEGRADED definition, §10.1 error-class row, §10.2 restart policy |
| TF-04 | §2.1, §D3, §14.2 parity matrix |
| TF-05 | Rejected — see `design-review.md` |
| EE-01 | §3.1 supervisor snapshot cache, §11.3 freshness + liveness watermark, Appendix A `Snapshot` |
| EE-02 | §10.2 budget/backoff/idle-crash escalation, §D3 quarantine rendering, §12 preset digest rule |
| EE-03 (P1) | §10.1 WTS session/topology row, §6.1 adaptive display reserve |
| EE-04 | §5.1 `docs/errors.yaml` registry + CI completeness, §14.2 |
| EE-05 (P1) | §9 audit hash-chain schema + deferred verification tooling |
| PM-01 | §8 step 2 credential intake rules, §12 secrets |
| PM-02 | §12 preset expansion/versioning, §6.2 digest |
| PM-03 | §6.1 structured advisories, §D3 admission view |
| PM-04 | §5.1 `X-Okaki-Certification` header, §D3 banner, §9/§11.3 watermarks |
| PM-05 | Rejected — see `design-review.md`; conformance vector suite (§14.2) and attention/paged-KV prototype milestone recorded as alternatives |

Applied from `docs/design-review.md` Round 3 — unified-view process-boundary adjudication (v0.0.2 → v0.0.3):

| Record | Design location(s) |
|---|---|
| PB-01 | Split retained (no text change required beyond pointers); D-3 deferred → §15, §16 OD-6 (gates G1…G6 live in the review record) |
| PB-02 | §2.3 steps 5–6, §10.1 boot-race row, §10.2 boot-window exclusion (real gap found by the debate) |
| PB-03 | §2.2 NVML bullet, §3.1 (`diag`), §3.2 (`gpu/init`, `backend`), §4.1, §5.2 `/admin/v1/gpu`, §11.1, App. A `Snapshot` |
| PB-04 | §2.3 step 5, §2.4 stall scope, §5.1 answer path, §10.1 boot-race row, §10.2 boot-window exclusion |
| PB-05 | §5.1 engine-startup error codes, §10.1 binary-missing row, §10.2 boot-window exclusion |
| PB-06 | §2.2 startup lock / worker lease bullets, §3.1 `supervisor`, new §10.4 |
| PB-07 | §5.2 status surface |
| PB-08 | §11.3 loaded-module inventory + WER bucket data |
| PB-09 | §5.3 handshake boundary invariant |
| PB-10 | §14.2 support-docs row, §15 operations-documentation bullet |
| PB-11 | §2.1 `okakictl` attribution (ADD-2 invariant vs. RT-ADMGT-004 wording) |
