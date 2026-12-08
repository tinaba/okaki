# Okaki — Development Plan for Version 0.1.0

**Version:** 0.0.1 (plan revision)
**Status:** Draft — pending review (see §6 Review and Approval Workflow)
**Author:** Project Manager (PjM)
**Target release:** v0.1.0 — the first certified release
**Normative inputs:** `docs/requirements.md` v0.0.1, `docs/design.md` v0.0.3, `docs/design-review.md` (Rounds 1–3)
**Normative language:** English (requirements §1.2); this file is a project record, not a normative requirements change

## 1. Purpose and Scope

This plan decomposes the certified first release (v0.1.0) into milestones and pull requests.
It is authored by the PjM; it does not change any requirement. Where the plan must interpret an
open decision, it records an assumption (§2) or schedules the decision at a fixed point (§3).

Goal: ship **v0.1.0 = the first certified release**, i.e. the complete Phase 1 scope of
requirements §22 — Windows 11 x64 + one RTX 3090, CUDA/cuBLASLt/NVML, GGUF, all four execution
classes, admission planning, exact quality policy, bounded continuous batching, documented
OpenAI and Anthropic compatibility profiles, web/CLI/API administration, and loopback-only
certified service — with every P0 requirement verified or certified and all P0 acceptance
scenarios passing (requirements §19, §20).

Explicitly **out of scope** for v0.1.0 (requirements §2.4, §22 Phase 2+): multi-GPU, model
splitting, portable-backend certification (RT-PORT-*), non-loopback certified exposure,
NVMe-dependent execution, and all P2 items. P1 follow-ons accepted during design review —
EE-03 enforcement polish, EE-05 audit-verification tooling, named-pipe transport (OD-5),
DPAPI token storage (OD-4) — remain deferred unless a reviewer promotes them with a change record.

## 2. Assumptions

| ID | Assumption | Consequence if wrong |
|---|---|---|
| A-1 | "v0.1.0" denotes the first certified release of requirements §22 Phase 1. The requirements document names this "the first certified release" without a semantic version; the plan adopts v0.1.0 per the product goal. | Re-scope only via a PjM + PSE decision record; no requirement text changes. |
| A-2 | `docs/requirements.md` is frozen. Any need to change normative text goes through the DOC-002 trio in the same PR and is treated as a schedule event. | Escalate to PSE for design impact before scheduling. |
| A-3 | A self-hosted Windows 11 x64 + RTX 3090 runner (certified environment) becomes available no later than the start of M13 and is used for all REL evidence (design §14.2). Provisioning starts in M0. | M13/M14 block; performance gates unverifiable. |
| A-4 | Team capacity is expressed in engineers, not dates; this plan orders work and sizes PRs. Calendar commitments are made per milestone once capacity is confirmed. | Cadence (§8) is indicative only. |
| A-5 | The conformance vector suite (GGUF/tokenizer/template/API vectors) is built only from public specifications and license-verified community vectors (design §4.1, REF-004…006); no code reuse from llama.cpp/ggml. | If vectors are unavailable, the affected component is blocked until Reference Records and vector sourcing complete. |
| A-6 | Design v0.0.3 is implementation-stable. New ambiguities found during coding become OD-n entries or design PRs first; code does not invent normative behavior. | Design PRs interrupt the milestone they block. |

## 3. Milestone Overview

Milestones are gates, not dates. A milestone closes only when its exit criteria are met and the
review gates of §6 are satisfied.

| Milestone | Theme | Key deliverable | P0 acceptance coverage | Depends on |
|---|---|---|---|---|
| M0 | Foundation & governance | Dual-toolchain repo, CI gates, error-code/runbook/reference governance | — | — |
| M1 | Control-plane shell | `okakid` boots standalone: config, stores, audit, health, log pipeline | — | M0 |
| M2 | Engine bootstrap & compatibility gate | Engine spawn, handshake, NVML/CUDA validation, supervisor + restart policy | AC-001, AC-002 (partial: no load yet) | M1 |
| M3 | Model ingest | GGUF loader, tokenizer, chat-template subset, path hardening, conformance runner | — | M0 |
| M4 | Admission planner | Budget model, capability gate, plan digest, dry-run/apply | AC-003..006 (planner level), NFR-P-007 | M2, M3 |
| M5 | Execution core | Backend seam, cuBLASLt GEMM, kernel set, weights placement, first real tokens | AC-008 (routes) | M2, M3, M4 |
| M6 | Serving engine | Paged KV, scheduler, continuous batching, hybrid overlap, sampling/grammar, cancellation, overload | AC-004 (runtime), AC-010 | M4, M5 |
| M7 | API compatibility | Three documented profiles + adapters + streaming + conformance suite | AC-009 | M6 |
| M8 | Model acquisition | Full RESOLVE→READY pipeline, resume, atomic registration, gated credentials | AC-011 | M1, M3 |
| M9 | Admin surfaces | `okakictl`, management API completion, confirm semantics, engine reset | — | M2, M4 |
| M10 | Web console | Rust→WASM console + CLI/API/UI parity suite | — | M9 |
| M11 | Quality integrity | Runtime-profile semantics, BEST_EFFORT allowlist, disclosure, audit | AC-007 | M4, M6 |
| M12 | Observability | Metrics, logs, diagnostic bundles (works with dead engine) | — | M2, M9 |
| M13 | Performance & endurance | Benchmark harness, certified runner, gates, soak, fault injection | AC-013, AC-014, AC-015 | M6..M12 |
| M14 | Release evidence & freeze | SBOM, notices, records, release manifest, RC + certification | AC-018 | all |

Dependency graph:

```mermaid
graph LR
  M0 --> M1 --> M2
  M0 --> M3
  M2 --> M4
  M3 --> M4
  M2 --> M5
  M3 --> M5
  M4 --> M5
  M4 --> M6
  M5 --> M6
  M6 --> M7
  M1 --> M8
  M3 --> M8
  M2 --> M9
  M4 --> M9
  M9 --> M10
  M4 --> M11
  M6 --> M11
  M2 --> M12
  M9 --> M12
  M7 --> M13
  M8 --> M13
  M11 --> M13
  M12 --> M13
  M10 --> M13
  M13 --> M14
```

## 4. Milestone Detail and Pull-Request Breakdown

PR estimates target **≤ ~400 non-generated lines of change per PR** (generated code and
vendored vector files excluded); anything larger must be split. Each PR ships its own tests;
feature flags/gates are fail-closed until the milestone that turns them on. PR IDs below are
plan-local (PR-001…) and map to real numbers when opened.

### M0 — Foundation & governance

**Goal:** the repo can build both toolchains in CI, and every governance artifact an
implementation PR later depends on (error codes, runbooks, reference/runtime-library records,
matrix schemas) exists as a reviewed, validated surface.

| PR | Scope | Requirement / design refs |
|---|---|---|
| PR-001 | Cargo workspace scaffold: `apps/okakid`, `apps/okakictl`, shared crates (`errors`, `api-types`, `config`); `rust-toolchain`; rustfmt/clippy config | design §14.1 |
| PR-002 | CMake + vcpkg manifest scaffold for `engine/` (`core`, `backend/cuda`); MSVC `/W4 /permissive-`; clang-tidy config | design §14.1, D1 |
| PR-003 | `proto/` schema per Appendix A (Lifecycle, Admission, Inference, Diagnostics, Health incl. `Handshake`); codegen wiring for both toolchains; CI check that generated descriptors match | design App. A, TF-01, §14.1 |
| PR-004 | `schema/errors.yaml` registry schema + seed codes (`OKK-CPV-0001`, `OKK-SEC-0101`, `OKK-SVC-0102`, `OKK-ENG-BINARY-MISSING`, `OKK-ENG-START-FAILED`, `OKK-BOOT-RACE`, `OKK-ENG-CRASH`, `OKK-ENG-HANG`) + codegen to Rust/C++ constants + public-docs generation | design §5.1, EE-04 |
| PR-005 | `docs/runbooks/` structure + index; CI link-completeness gate: every registry code resolves to a runbook entry | design §14.2, PB-10 |
| PR-006 | Reference Records under `docs/references/` for: GGUF spec, Jinja spec, llama.cpp/ggml (candidate only), OpenAI/Anthropic API specs, Leptos/Dioxus/Trunk, axum/tokio/tonic/rusqlite/RustCrypto/gRPC/protobuf | REF-004…REF-006, design App. B |
| PR-007 | CI extension: fmt/clippy/`cargo deny`, clang-tidy, codegen-drift, runbook-link check; certified-runner job skeleton | OSS-002/007, design §14.1 |
| PR-008 | `schema/compatibility.yaml` + `schema/capability/*.yaml` schemas + validator (schemas only; certified values filled when measured) | RT-COMP-001, RT-OP-001/002 |

**Exit criteria:** `main` builds and lints green in both toolchains; a fake `OKK-*` code added
without a runbook fails CI; Reference Records complete for Appendix B candidates.
**Decision scheduled:** start certified-3090 runner provisioning (A-3).

### M1 — Control-plane shell

**Goal:** `okakid` runs as a fail-closed, observable control-plane process with no engine —
everything AC-002 requires of the control plane except the engine itself.

| PR | Scope | Requirement / design refs |
|---|---|---|
| PR-009 | Config loader: `%ProgramData%\Okaki\config.toml`, strict schema, unknown-key reject, fail-coded startup abort | design §12, SEC-002 (parse) |
| PR-010 | Loopback-bind enforcement (`127.0.0.1` literals; non-loopback → `OKK-SEC-0101`); certification-watermark plumbing (`X-Okaki-Certification`) | SEC-001/002/003, PM-04 |
| PR-011 | SQLite open/migrations: registry, staging, audit `(seq, ts, actor, operation, target, result, correlation_id, payload_digest, prev_hash)`, plan history; WAL recovery + integrity check | SEC-008, EE-05, RT-COMP (§10.1 registry row) |
| PR-012 | Audit writer: hash-chained append, actor model (`local-user:<sid>`, `api:<bind>`, `system`) | SEC-008 |
| PR-013 | HTTP shell: `/healthz`, `/readyz` from memory-resident state, `/admin/v1/version`; correlation-ID middleware; structured error envelope | design §5.1, PB-04, RT-API-006 |
| PR-014 | Startup lock (named mutex, second instance → `OKK-SVC-0102`); status-surface skeleton (worker fields default `none`) | design §10.4, PB-06/07 |
| PR-015 | Log pipeline: structured JSON, event codes, UTC timestamps; redaction allowlist sink + secret-scan test fixture | OBS-003/006, SEC-005 |

**Exit criteria:** boots with valid config; every config/bind negative test fails closed with a
registry code and runbook; health endpoints answer without touching any GPU path.

### M2 — Engine bootstrap & compatibility gate

**Goal:** the two-process topology is real: supervised engine, token-authenticated gRPC,
certified-startup validation, restart/quarantine policy. AC-001 and AC-002 become testable.

| PR | Scope | Requirement / design refs |
|---|---|---|
| PR-016 | `okaki-engine` main: gRPC server on ephemeral loopback port, instance token from stdin, `Handshake` (proto version + capability bitmap, fail-closed `OKK-CPV-0001`) | D5, TF-01, PB-09, design §5.3 |
| PR-017 | `gpu/init`: NVML init/enumeration, GPU-UUID identity, version queries; `Health`/`Snapshot` telemetry (engine is sole NVML owner) | RT-BE-004, PB-03 |
| PR-018 | Compatibility validation: CUDA driver/runtime/cuBLASLt/NVML vs machine-readable matrix; `COMPAT_FAIL_CLOSED` state; model-load disabled while health stays live | RT-BE-005, RT-COMP-001..004, AC-001/002 |
| PR-019 | Supervisor: spawn with token, heartbeat, lifecycle states, last-known-good engine snapshot cache with freshness stamps | design §2.3, §3.1 supervisor, EE-01 |
| PR-020 | `/readyz` + status reflect engine state (`healthy`/`degraded`/`not_ready`/`COMPAT_FAIL_CLOSED`) from cached snapshot only | RT-COMP-008, PB-04 |
| PR-021 | Worker lease + orphan reaping at startup; graceful shutdown order engine→control-plane; pre-spawn binary probe (`OKK-ENG-BINARY-MISSING`) | design §10.4, PB-05/06, RT-SVC intent |
| PR-022 | Restart policy: exponential backoff, 15-min budget, quarantine + `admin/v1/engine/reset` (audited, confirm), boot-window exclusion (`OKK-BOOT-RACE`), idle-crash escalation | design §10.2, TF-03, EE-02, PB-04/05 |

**Exit criteria:** driver-spoof fault injection reproduces AC-002; kill-loop injection lands in
quarantine within the budget; control plane survives engine death at every stage.

### M3 — Model ingest (loader, tokenizer, templates)

**Goal:** any GGUF can be parsed, verified, and understood — safely — with a CI conformance
oracle. This milestone establishes the correctness bar for everything that follows.

| PR | Scope | Requirement / design refs |
|---|---|---|
| PR-023a | GGUF reader primitives: magic/version/alignment, bounded read cursor whose ceilings are derived from the file size, overflow-checked header and metadata-KV parsing; hand-built minimal fixtures | SEC-006, design §3.2 loader |
| PR-023b | Tensor table / index parsing (overflow-checked offsets, alignment, shapes), tensor-name and KV validation, hardening corpus (malformed/truncated/adversarial generator + fuzz-lite harness), error codes and runbooks | SEC-006, design §3.2 loader |
| PR-024a | Engine-side metadata extraction: architecture, quantization / token type, tokenizer params, raw chat template; typed tensor-table summary and unit tests (no proto change) | RT-ADM-002 input, design §3.2 |
| PR-024b | Control-plane registration-time summary cache: `ModelSummary` type, digest, persistence, and the NFR-P-007 indexed read path (acquisition wiring stays in M8). Held by the open engine↔control-plane metadata-boundary decision (issue #112, proposed as OD-7 in `docs/design.md` §16) | NFR-P-007, RT-ADM-002 input, OD-7 |
| PR-025a | `tests/conformance/` harness: vector format, runner, CI job, and `scripts/ci_paths.sh` area mapping — skeleton with no implementation yet | REF-008, A-5, design §14.2 |
| PR-025b | Tokenizer per the GGUF tokenizer spec: vocab/merges, pre-tokenizer subset, special and added tokens, encode/decode; BPE first so the vectors go green | REF-008, A-5, design §7.3, §14.2 |
| PR-026a | `schema/templates/jinja-subset.yaml`: versioned subset spec listing supported and unsupported constructs — specification only | TF-02, design §7.3 |
| PR-026b | Bounded Jinja-subset parser/renderer (lexer, parser, non-recursive evaluator with depth and size ceilings) plus unit and property tests | TF-02, design §7.3 |
| PR-026c | Template-support-matrix data (construct × model family), fail-closed registration check, and `chat_template_digest` computation and storage (no console/CLI surface) | TF-02, RT-ADM-002 input, design §7.3 |
| PR-027 | Path security: Windows canonicalization, approved roots, `..`/drive-absolute/device/ADS/reparse rejection + traversal corpus | SEC-007 |

**Split note:** PR-023…PR-026 are decomposed into lettered sub-PRs because the scope of each
original row exceeds the §5 limit of roughly 400 non-generated lines with one concern per PR.
The suffixes are local to M3 — PR-028…PR-091 keep their numbering, and PR-027 needs no split.
Additional tokenizer families (WordPiece, Unigram) are added as a follow-up row only if the
seeded certified model list requires them.

PR-023b is further split into **PR-023b-1** (bounded tensor-table/index parsing plus its
unit tests and the `OKK-MDL-GGUF-*` codes and runbook) and **PR-023b-2** (the hardening
corpus: malformed/truncated/adversarial generator and the fuzz-lite harness). The parser and
the corpus generator are separate concerns and together they overrun the §5 limit; the corpus
also needs the parser's status surface to exist first, so the split is also a dependency
order. PR-023b-1 keeps one concern — parsing — and defers everything that only *tests* the
parser.

**Exit criteria:** malformed-truncation and adversarial-vector corpora fail closed; tokenizer and
template vectors green for the seeded certified model list; no unbounded allocation under fuzz-lite.

### M4 — Admission planner

**Goal:** dry-run/apply contract complete before any GPU allocation: the four execution classes,
digests, revalidation, and advisories.

| PR | Scope | Requirement / design refs |
|---|---|---|
| PR-028 | Budget model: VRAM/RAM terms per §6.1, execution-class classification, manual-`g` validation on the same path | RT-MEM-001..007, design §6.1 |
| PR-029 | Capability gate: matrix load/schema validation, op-coverage check fails before allocation | RT-OP-001..004, design §6.3 |
| PR-030 | Canonical-JSON plan digest + hardware-snapshot digest (canonicalization rules stated exactly) | RT-ADM-003/005, design §6.2, TF determinism |
| PR-031 | Dry-run: `Admission.DryRun` gRPC + `/admin/v1/admission/dry-run` returning the A.3 shape; ≤10 s for indexed manifest | RT-ADM-001/002/003, NFR-P-007, AC-006 |
| PR-032 | Structured advisories `{suggestion_kind, field, target_value, expected_effect, kb_id}`: persistence + identical CLI/API rendering | RT-ADM-008, PM-03 |
| PR-033 | Apply: revalidation + digest-mismatch reject + load-only-after-admission + invalidation on config change | RT-ADM-004..007, design §6.2 |

**Exit criteria:** AC-003..AC-006 planner-level tests pass with synthetic models; digest
reproducibility test (byte-identical across runs/platforms); invalidation matrix passes.

### M5 — Execution core

**Goal:** one real token generated end-to-end on the 3090 in `FULL_GPU`, with measured numerical
tolerance. De-risk spike runs in parallel from the start of this milestone.

| PR | Scope | Requirement / design refs |
|---|---|---|
| PR-034 | Backend abstraction seam: context, allocations (device + pinned), streams/events, error translation; vendor types isolated | ARC-003/004, design §4.2 |
| PR-035 | cuBLASLt GEMM foundation + algorithm cache with the full RT-BE-009 key and rejection on key change | RT-BE-003/009/010 |
| PR-036 | Kernels I: dequant (Q4_K_M first), elementwise, logits; capability-matrix rows for each | RT-OP-003, design §4.1 |
| PR-037 | Kernels II: RMSNorm/LayerNorm, RoPE, softmax, activation; matrix rows | RT-OP-003 |
| PR-038 | Kernels III: attention + KV-cache read/write ops; matrix rows | RT-OP-003 |
| PR-039 | Weight loader: mmap → placement by contiguous layer index (GPU/CPU); handle accounting for unload | RT-MEM-001/002, NFR-R-009 prep |
| PR-040 | Numerical harness: per-op tolerance tests vs reference vectors; regression hook | RT-OP-007, AC-008 |
| PR-041 | Minimal forward pass + greedy sampling → `GenerateStream` deltas over gRPC (single slot) | RT-SRV-001 (partial), RT-COMP-007 |
| PR-042 | `diag-routes` per-operation route reporting (no per-token logging) | RT-OP-006 |
| PR-043 | **Spike (time-boxed, parallel):** attention/paged-KV throughput probe on 3090 feeding NFR-P gate work | PM-05 alternative, design §13 |

**Exit criteria:** certified model generates coherent output; every op in the graph has a
certified matrix row; numerical deltas inside approved tolerances with raw data archived.

### M6 — Serving engine

**Goal:** production serving loop: slots, batching, hybrid execution, grammar, cancellation,
backpressure.

| PR | Scope | Requirement / design refs |
|---|---|---|
| PR-044 | Paged KV block manager + slot lifecycle + ownership audit on release | RT-SRV-002, NFR-R-005 prep |
| PR-045 | Scheduler: bounded queue (default 128, validated range), FIFO-with-aging, 30 s wait timeout | RT-SRV-004..007, AC-010 fairness |
| PR-046 | Continuous batching loop + micro-batch composition + atomic KV reservation or stay queued | RT-SRV-003, design §7.2 |
| PR-047 | Hybrid plans: CPU-layer AVX2 execution + copy-stream activation overlap; offloaded-layer reporting | RT-MEM-002/006, AC-004, hybrid TPS gate |
| PR-048 | Sampling: temperature/top-k/p + grammar/JSON-Schema constrained decode, compile-before-first-token, enforce-or-reject (OD-2 decided here) | RT-API-008, design §7.3 |
| PR-049 | Cancellation: stream close → queue/batch removal, KV reclaim ≤ 2 s (timed test) | RT-API-007, RT-SRV-009 |
| PR-050 | Overload path: engine load estimate → control-plane 429 + `Retry-After`; streaming/non-streaming parity | RT-SRV-008/012 |

**Exit criteria:** AC-010 pass incl. starvation test; cancellation timing test under load;
hybrid plan executes with reported offloaded layers and no per-token weight transfer.

### M7 — API compatibility

**Goal:** the three certified profiles pass their conformance suites; no silent semantics.

| PR | Scope | Requirement / design refs |
|---|---|---|
| PR-051 | `docs/api/` profile doc + conformance-client harness for OpenAI Chat Completions | RT-API-001/004 |
| PR-052 | Chat Completions adapter: supported/ignored/rejected field enforcement (semantic-changing → reject) | RT-API-005, design §5.1 |
| PR-053 | SSE streaming events, finish-reason mapping, error mapping for chat profile | RT-API-004, design §5.1 |
| PR-054 | OpenAI Responses profile doc + adapter | RT-API-002 |
| PR-055 | Anthropic Messages profile doc + adapter | RT-API-003 |
| PR-056 | Correlation-ID propagation + tool-call behavior conformance across profiles | RT-API-006, RT-API-004 |

**Exit criteria:** AC-009 pass on pinned client versions; profile docs reviewed by PSE;
negative-field suite rejects every semantic-changing unsupported field.

### M8 — Model acquisition (parallel track)

**Goal:** AC-011 — interrupted, resumed, gated, atomic — never exposes a partial model.

| PR | Scope | Requirement / design refs |
|---|---|---|
| PR-057 | `source_ref` grammar + immutable revision resolution | RT-MOD-001, design §5.4 |
| PR-058 | PRECHECK: size/capacity/format/license/auth evaluation; gated-model operator acceptance (modal/CLI, audited) | RT-MOD-002, PM-01 |
| PR-059 | Staging: content-addressed invisible directory, range-request resume at verified boundaries, age-limited discoverable/removable cleanup (audited endpoint) | RT-MOD-003/004/009 |
| PR-060 | VERIFY + REGISTER: SHA-256 all files; atomic commit (SQLite txn + directory rename); full manifest per A.1/RT-MOD-011 | RT-MOD-005/006/011, AC-011 |
| PR-061 | Credential intake: env/interactive/request-time-only bearer; config-parse key-name rejection; never-echo tests | RT-MOD-010, PM-01, SEC-005 |
| PR-062 | Interrupt matrix: kill at every pipeline state → resumable or removable, never `READY`; `trust_remote_code` absence test | RT-MOD-007/008, AC-011 |

**Exit criteria:** kill-at-every-stage injection suite passes; credential redaction scan clean.

### M9 — Admin surfaces (parallel track)

**Goal:** operators can do everything through CLI and management API with confirm semantics.

| PR | Scope | Requirement / design refs |
|---|---|---|
| PR-063 | `okakictl` scaffold: status/version/config show against management API; connection reuse | RT-ADMGT-001, NFR-P-001/005 |
| PR-064 | models list/import/status/delete/alias + load/unload (API + CLI) | RT-ADMGT-002 |
| PR-065 | Confirm semantics: API `confirm` field / CLI `--force` / (UI hook later) on destructive ops | RT-ADMGT-003 |
| PR-066 | Status surface completion: worker PID, VRAM holder, last-crash code, quarantine + restart count, snapshot freshness | design §5.2 PB-07, EE-02 |
| PR-067 | Config presets: expand-to-explicit-TOML, `config show` with source markers, expanded values in snapshot digest | design §12, PM-02, RT-ADM-007 |
| PR-068 | Stable-code sweep: every management surface returns registry codes; generated CLI help includes code index | RT-ADMGT-004 |

**Exit criteria:** CLI↔API parity matrix green (console slot reserved for M10).

### M10 — Web console (parallel track)

**Goal:** pure-API-client console, same-origin, feature-equivalent, no Node on the operator box.

| PR | Scope | Requirement / design refs |
|---|---|---|
| PR-069 | **Spike (time-boxed, resolves OD-1):** Leptos vs Dioxus CSR → Reference Records updated + decision recorded in design §16 | design §16 OD-1, ADD-3 |
| PR-070 | Console scaffold: Trunk build, static assets embedded/served by `okakid`, same-origin serving | design §2.1, D3 |
| PR-071 | Views: health/status with quarantine rendering (restart count + last error) and persistent certification banner | EE-02, PM-04, D3 |
| PR-072 | Admission view: structured advisory rendering (limiting resource, largest feasible plan, next step + KB link) | PM-03 |
| PR-073 | Operations views: models/aliases/load with modal confirms; profiles/allowlist; diagnostics export; audit query | RT-ADMGT-002/003 |
| PR-074 | CLI/API/UI parity suite against the certified feature set | TF-04, RT-ADMGT-001 |

**Exit criteria:** parity suite green; console contains zero business logic (PSE-verified);
bundle size under agreed budget.

### M11 — Quality integrity

**Goal:** AC-007 — no silent semantic change is even expressible.

| PR | Scope | Requirement / design refs |
|---|---|---|
| PR-075 | Profile engine: `EXACT` reject-on-invariant, `PERFORMANCE`/`CAPACITY` preserve-identity rules | RT-QI-001..003, design §6.1 |
| PR-076 | `BEST_EFFORT` allowlist data model: field, range, approver, rationale, expiration, API behavior; prohibited changes structurally absent | RT-QI-004/005/009 |
| PR-077 | Authorization + disclosure: propose-then-authorize flow; `effective_runtime_profile` + `fallback_decisions` metadata; full audit record | RT-QI-006/007/008, AC-007 |

**Exit criteria:** negative suite proves every RT-QI-001 prohibited operation fails closed under
every profile; metadata and audit inspection tests green.

### M12 — Observability (parallel track)

**Goal:** a support engineer can reconstruct any incident from exported artifacts alone.

| PR | Scope | Requirement / design refs |
|---|---|---|
| PR-078 | Metrics: full OBS-001 set incl. alias+revision labels; per-core atomics with async flush; ≤3 % monitoring-overhead test | OBS-001/002, NFR-P-006 |
| PR-079 | Diagnostic bundle builder: bounded time/size, redaction re-scan, dead-engine mode from snapshot cache, loaded-module forensics + WER data; `okakictl diag export` | OBS-004/005, EE-01, PB-08 |
| PR-080 | Audit query API + bundle secret-scan on fixtures | SEC-008, SEC-005, design §9 |

**Exit criteria:** bundle from a force-killed engine contains fresh-stamped last-known-good
state; secret-scan and size/timeout budget tests green.

### M13 — Performance & endurance

**Goal:** AC-014, AC-015 and the §13.2 gates pass on the certified environment with archivable
raw data.

| PR | Scope | Requirement / design refs |
|---|---|---|
| PR-081 | `perf/` harness: raw per-run JSON, percentile method, runner environment guards (thermal/power/background-load invalidation) | NFR-P-003/004/008/009 |
| PR-082 | Certified 3090 Windows runner integrated into CI with environment fingerprinting | A-3, REL-001 |
| PR-083 | Performance certification profile: pinned model/revision/digest, thresholds from §13.2, measured runs; tuning loop to close gaps | NFR-P-002, design §13 |
| PR-084 | 100-cycle load/unload regression: VRAM/RAM slope assertions, registry integrity | AC-014, NFR-R-005/009 |
| PR-085 | 8-hour nightly soak: success-rate, degradation, queue-timeout gates | AC-015, NFR-R-001..008 |
| PR-086 | Fault-injection suite completion: engine kill/hang, driver-version spoof, disk-full staging, OOM injection — full AC-013 with in-flight requests | AC-013, NFR-R-010, RT-COMP-006/007 |

**Exit criteria:** all §13.2 table thresholds met at approved percentiles; AC-013/014/015 pass
twice consecutively (flake control).

### M14 — Release evidence & freeze

**Goal:** AC-018 — the release manifest binds everything; certification claims are provable.

| PR | Scope | Requirement / design refs |
|---|---|---|
| PR-087 | SBOM generation (Rust + vcpkg) + third-party notices + `cargo deny` policy hardening | OSS-002/003/006 |
| PR-088 | Runtime Library Records completed for every linked library (name, vendor, version, digests, redistribution terms) | OSS-004/005 |
| PR-089 | Runbook library completed for every emitted code + link gate enforced on release branch | PB-10, design §15 |
| PR-090 | Release manifest + evidence bundle: requirement results, acceptance results, raw perf/endurance data, matrix revisions, known limitations, owner/reviewer/retention | REL-001..006, AC-018 |
| PR-091 | RC tag + certification checklist: map each requirement §23-style condition to artifact digests; no P0 placeholder, no override in evidence | REL-005, DOC-004 |

**Exit criteria:** independent evidence walk-through by PSE and SA finds no missing P0 artifact;
v0.1.0 tagged with the manifest digest.

## 5. Pull-Request Policy

1. **One concern per PR** (pr-workflow ground rule). Schema PRs precede implementation PRs;
   tests ship with the code they cover.
2. **Size:** target ≤ ~400 non-generated lines; split by layer (e.g. matrix rows separate from
   kernel implementations) rather than shipping a milestone component at once. Generated code,
   vendored vectors, and lockfiles do not count but must be reviewable separately.
3. **Traceability:** every PR body references requirement IDs (`Implements RT-ADM-004`), the
   task issue that tracks it (`Refs #<n>`, §11), and, where applicable, design sections and
   review-record IDs. `docs/requirements.md` is never touched outside a DOC-002 trio.
4. **Conventions:** conventional commits; Copilot App co-author trailer; PR template copied
   verbatim with test **commands and results**; squash-merge with branch deletion on
   authorization (pr-workflow skill).
5. **Fail-closed integration:** features land dark (disabled by config/state) until the
   milestone exit turns them on; no long-lived feature branches.
6. **CI:** `docs.yml` gates plus the new M0 gates must be green before review request; a
   pending check is a wait, not a failure.

## 6. Review and Approval Workflow

| Role | Responsibility in this plan |
|---|---|
| **Project Manager (PjM)** — author | Owns schedule, milestone gates, scope control, risk register, and escalation. Issues weekly progress reports against §8. |
| **Software Architect** | Reviews **overall progress validity**: milestone ordering, dependency integrity, critical-path risk, architecture drift between design v0.0.3 and merged reality. Signs off each milestone gate; may reorder milestones or demand a design amendment. Named sign-off owner; the evidence it reviews and its handoff to PjM are defined in `.github/skills/software-architect/SKILL.md`. |
| **Principal Software Engineer** | Reviews **implementation and technical validity**: every PR is reviewed by or adjudicated by the PSE (per pr-workflow, role review is advisory, CI is authoritative — but a PSE veto blocks merge). Owns design-traceability and adjudicates deviations, OD resolutions, and any requirement-impact question before it reaches requirements. |
| **Escalation Engineer (support-engineer role)** | **Technical support to the two reviewers**: assists PR reviews on failure paths, restart/quarantine behavior, diagnostic-bundle and runbook surfaces; supplies fault-injection scenarios for M2/M5/M6/M13 test suites; runs supportability walk-throughs at M9, M12, and before RC. Does not gate merges independently. |

Gate sequence per milestone: PRs merge under PSE review → milestone exit review: SA checks
progress validity, PSE checks technical completeness, EE presents supportability walk-through →
PjM records exit (or hold) in this plan's change history. A change-history record must state the
SA progress-validity result; an exit cannot be recorded while that result is missing. Design gaps
found during execution are raised to the PSE, who routes them to a design PR (new OD-n or design
revision) — never silently absorbed into code.

## 7. Critical Path and Parallelism

Critical path: **M0 → M1 → M2 → M3(∥) → M4 → M5 → M6 → M7 → M13 → M14**.
Parallel tracks that can run against dedicated lanes: M3 (after M0), M8 (after M1+M3), M9
(after M2+M4), M10 (after M9), M11 (after M4+M6), M12 (after M2+M9), M5-spike PR-043.
M13 cannot start before AC-013-class stability; M14 is evidence assembly only — if earlier
milestones archived raw data as they went (required), M14 is short.

## 8. Cadence and Reporting

- Indicative cadence per milestone at a steady state of 2–4 PRs/week/track: M0 2 weeks,
  M1 2, M2 3, M3 3, M4 3, M5 4, M6 3, M7 3, M8 3, M9 2, M10 3, M11 2, M12 2, M13 4,
  M14 2 — **~37 weeks single-track, ~20–24 weeks with two parallel tracks**. Numbers are
  planning anchors for the SA validity review, not commitments (A-4).
- Weekly PjM report: PRs merged/open/blocked, requirement-ID burn-down against requirements
  §20 verification families, risk register deltas, certified-runner status. All of these are
  read from Issues and Milestones (§11), not maintained separately.
- Milestone exit adds a row to the change history below.

## 9. Risk Register

| ID | Risk | Likelihood/impact | Mitigation (owner) |
|---|---|---|---|
| R-1 | Custom-kernel throughput misses NFR-P gates (§13.2 decode/TTFT/hybrid ≥8 tok/s) | High / blocks release | PR-043 spike from M5 start; tuning budget inside M13; SA re-validates gate feasibility at M5 exit before serving work scales (PSE) |
| R-2 | Certified 3090 runner unavailable or flaky | Medium / blocks M13, M14 evidence | Provisioning starts M0; nightly smoke from M2; fingerprinting detects config drift (PjM) |
| R-3 | Chat-template subset misses a certified model family late (TF-02 class) | Medium / rework | Seed template matrix data in PR-026c with broad family sampling; PM-visible fail-closed UX so misses are user-legible (PSE/PM) |
| R-4 | Conformance-vector licensing stalls a component | Medium | REF-004…006 records land in PR-006 with alternates; vectors are gate-not-invent (A-5) (PjM) |
| R-5 | Grammar constrained-decoding (OD-2) scope creep | Medium | JSON-Schema-first ruling in PR-048; extensions need ARC-005-style gate (PSE) |
| R-6 | Scope creep from P1 items | Medium | §1 exclusion list is binding; PjM rejects; any promotion needs an approved change (PjM) |
| R-7 | Web console grows business logic (TF-04 class) | Low | Parity suite PR-074 + PSE logic-purity check at M10 exit (PSE) |
| R-8 | Flake in 8-hour soak delays RC | Medium | AC-015 double-pass in M13 exit criteria; soak starts nightly the day the harness lands (PjM) |

## 10. Definition of Done

A milestone is done only when: all its PRs are merged and green; its epic issue and sub-issues
are closed (§11); exit-criteria tests are in CI and passing on `main`; every new `OKK-*` code
emitted by the milestone has a registry entry and a runbook; requirement burn-down rows are
updated; and the gate sequence of §6 has run.
v0.1.0 itself is done only when every P0 requirement maps to executed evidence (requirements
§20), all P0 acceptance scenarios pass on the certified environment, the release manifest
digests everything (REL-006), and no P0 placeholder, waiver, or developer override remains
(REL-005, DOC-004) — the conditions of requirements §23 applied to v0.1.0.

## 11. Issue Tracking

Progress and task management live in GitHub **Issues** and **Milestones**. This plan remains the
source of the *decomposition* — what the work is, why it exists, and in what order — but it is no
longer the live status board. Every remaining task through the v0.1.0 release is registered as an
issue.

### 11.1 Structure

| Object | Meaning |
|---|---|
| **Milestone** `M3` … `M14` | One planned milestone. Its description carries the plan goal, exit criteria, acceptance scenarios, and dependencies from §3/§4. |
| **Epic issue** `[Mn] <milestone name>` | Parent tracking issue of a milestone. Carries the same goal and exit criteria plus the §6 sign-off sequence. |
| **Task issue** `PR-0NN: <plan row>` | One issue per planned pull request in §4, created as a sub-issue of its milestone epic. The body carries that plan row's requirement and design references. |
| **Cross-cutting issue** | Work the plan references but does not decompose into a single PR: certified-runner provisioning (A-3/R-2), conformance-vector sourcing (A-5/R-4), Windows CUDA build verification, certified matrix version fields, and the pre-release security review of the deferred items. |

M0–M2 are complete; their plan rows are kept here as the historical record and are not
re-registered as open issues.

### 11.2 Labels

- `area:*` routes by subsystem: `control-plane`, `engine`, `api`, `model`, `admin`, `console`,
  `observability`, `performance`, `release`, `governance`, `security`.
- `type:*` states the role: `epic`, `task`, `spike`, `decision`, `docs`, `blocked`.
  `type:spike` marks a time-boxed probe (PR-043, PR-069); `type:decision` marks an open design
  decision from `docs/design.md` §16; `type:blocked` marks work stopped on an external dependency.

Every open issue carries exactly one `area:*` and one `type:*` label, plus a milestone whenever it
belongs to one.

Issue forms cannot apply a label chosen in the form body — only the form's own `labels` list is
applied at submission. The `Area` answer in a form is therefore a request, not a label, and a
maintainer applies the matching `area:*` label at triage. The five issue forms each carry their
static `type:*` label; `type:spike` and `type:decision` are separate forms, because a form cannot
switch its own label.

### 11.3 Dependencies

Ordering is expressed with GitHub's native *blocked by* / *blocks* relations, so the critical path
of §7 and the parallel tracks are readable from the issue graph without this document.
Completed milestones are recorded as complete in issue text rather than as open blockers.

### 11.4 Reporting

The weekly PjM report (§8) and the milestone exit records (§6) read their state from Issues:
open/closed counts per milestone, sub-issue progress on each epic, and the blocked-issue list.
No document restates a task list that Issues do not carry.

### 11.5 Working rules

1. A PR references its task issue (`Refs #<n>`), and closes it when the issue is the whole PR.
2. Work not covered by a task issue gets an issue first. New ambiguities found during coding
   become `type:decision` issues tied to an OD-n entry (A-6); code does not invent normative
   behaviour.
3. Promoting anything out of the §1 exclusion list needs an approved change (R-6), recorded on
   the issue before any code lands.
4. Milestone exit closes the epic and its open sub-issues; the exit record still lands in the
   change history of §12.

## 12. Change History

- 0.0.1 — Initial plan by PjM: v0.1.0 = first certified release (A-1); 15 milestones
  (M0…M14), 91 planned PRs; review workflow assigned (TF: progress validity; PSE: technical
  validity; EE: reviewer support); risk register seeded.
- 0.0.2 — M0 exit (PjM record): PR-001…PR-008 landed on `tinaba-milestone-m0` — Cargo
  workspace; CMake+vcpkg engine scaffold; proto schema with dual-toolchain codegen +
  inventory drift gate; error registry + codegen + drift gate; runbooks + link gate;
  Appendix B reference records (docs/references/, A.1×9 + A.2×7); CI gates (rust/deny/
  engine-win/clang-tidy/codegen-drift/certified-runner skeleton); compatibility +
  capability matrix schemas with validator. Exit criteria met: Rust and C++ toolchains
  build/lint green; fake `OKK-*` code without runbook fails CI (verified); Reference
  Records complete for all Appendix B candidates. Open items (escalated at exit): A-3
  certified-3090 runner provisioning start decision; REF-005 unverified-license items
  (Anthropic docs page, RustCrypto per-crate, protobuf NOASSERTION); all matrix version
  fields pending-certified-testing until A-3 evidence lands.
- 0.0.3 — M2 exit (PjM record): PR-016…PR-022 landed — `okaki-engine` bootstrap (gRPC on
  ephemeral loopback, stdin instance-token, handshake policy fail-closed `OKK-CPV-0001`);
  NVML probe + Health/Snapshot telemetry; compatibility evaluation vs machine-readable
  matrix with `COMPAT_FAIL_CLOSED`; Rust `okaki-supervisor` crate (spawn, heartbeat,
  lifecycle, last-known-good snapshot cache); `/readyz` + status mapped from cached
  snapshot only; worker lease + orphan reaping + graceful shutdown order
  engine→control-plane (`OKK-ENG-BINARY-MISSING`); restart policy with exponential
  backoff, 15-min budget, quarantine, audited confirm-gated
  `POST /admin/v1/engine/reset` (`OKK-ADM-0001`); boot-window exclusion
  (`OKK-BOOT-RACE`). Exit criteria met: 5 engine ctest targets + 30 Rust workspace
  tests green (incl. supervisor integration suite with fake engine); clang-tidy clean;
  governance gates green (deny, gen-errors, runbooks, proto inventory, matrix);
  end-to-end smoke of supervisor-managed boot, reset confirm-gate and graceful
  shutdown verified locally. Open items: NVML path exercised only via fake probe on
  CI (real-3090 evidence deferred to A-3); Windows CUDA build verification pending
  on this PR's `engine-windows` job.
- 0.0.4 — Progress management migrated to GitHub Issues and Milestones (§11): 12 milestones
  M3…M14, 12 milestone epic issues, one task issue per remaining planned PR (PR-023…PR-091),
  and 6 cross-cutting issues for work the plan did not decompose into a single PR
  (certified runner, conformance-vector corpus, Windows CUDA build verification, certified
  matrix version fields, pre-release security review, issue-tracking adoption). The four
  pre-existing issues are triaged into the new scheme rather than duplicated. This document
  and `docs/design.md` §16 keep their normative content; §5, §8 and §10 now reference the
  issue graph instead of restating task lists.
- 0.0.5 — M3 re-decomposition (PjM record): §4 M3 splits PR-023…PR-026 into lettered sub-PRs
  (PR-023a/b, PR-024a/b, PR-025a/b, PR-026a/b/c) because each original row's scope exceeds the
  one-concern / ≈400-non-generated-line limit in §5; PR-027 is unchanged. The suffixes are local
  to M3, so PR-028…PR-091 and the 91-PR count stay valid, and no requirement or design text
  changes. Task issues are re-scoped to one slice each and the remaining slices are filed as new
  issues; ordering is carried only by native *blocked by* relations (§11.3). PR-024b is gated on
  the open engine↔control-plane metadata-boundary decision (issue #112; proposed as OD-7 for
  `docs/design.md` §16, not yet recorded there). Additional tokenizer families beyond BPE are
  out of M3 scope unless the seeded certified model list requires them.
  - 0.0.6 — PR-023b split (impl record): §4 M3 splits PR-023b into **PR-023b-1** (bounded
    tensor-table parsing, its `OKK-MDL-GGUF-*` codes and runbook) and **PR-023b-2** (the
    hardening corpus generator and fuzz-lite harness), because parser and corpus are separate
    concerns and together exceed the §5 limit; the corpus additionally needs the parser's
    status surface first. No requirement or design text changes and the 91-PR count is
    unchanged — the suffixes stay local to M3. Recorded alongside OD-7 being accepted in
    `docs/design.md` §16.
- 0.0.7 — OD-8 recorded (design record): `docs/design.md` §16 gains **OD-8** — GGUF tensor
  `type` codes that upstream has left unassigned (4, 5, 31–33, 36–38 at the pinned revision)
  are **rejected at tensor-table parse** instead of being accepted up to the format ceiling;
  the accepted set is deliberately **not** pinned, so `kMaxGgufTensorType` stays a ceiling.
  Rationale: the reference states its type enum mirrors a header that gains new values, so an
  allowlist would reject a valid new model — an availability regression, not a fail-closed win.
  The rejection surfaces as the existing `OKK-MDL-GGUF-MALFORMED`, so no error-registry change
  and no codegen. Observed facts and the refresh rule (re-derived by review at reference-record
  review time; vendoring the upstream header for a test comparison is barred by REF-002/REF-003)
  are pinned in `docs/references/gguf-spec.md` as observation record `gguf-spec-type-codes`.
  Applied to `docs/design.md` §3.2 module `loader`; the `gguf_tensor_table.h` ceiling comment is
  corrected so it no longer implies the upper bound is the whole check. **PR-023b-2 (issue #124)
  now carries the parser-side check and its tests** against that reference; §4 row scope and the
  91-PR count are unchanged. `docs/requirements.md` is untouched — SEC-006 covers bounded
  resource use on untrusted input, and this is recorded as an interpretation via the OD entry,
  not a new requirement (issue #129).
- 0.0.8 — Milestone sign-off owner assigned (process record): the `technical-fellow` skill was
  removed while §6 still assigned progress-validity review and milestone sign-off to that role,
  leaving PjM with no designated reviewer for the gate (issue #22). The role is now **Software
  Architect**, which is the only surviving skill whose declared scope covers milestone ordering,
  dependency integrity, critical-path risk and architecture drift; `cto` deliberately stops at
  portfolio-level technology strategy and does not inherit the gate. §6's role table and gate
  sequence, the M14 exit criterion in §4, the cadence note in §8 and risk R-1 in §9 now name SA
  instead of TF. The gate itself is unchanged: same scope, same position in the sequence, same
  authority to reorder milestones or demand a design amendment.
  `.github/skills/software-architect/SKILL.md` gains the milestone sign-off section that defines
  the evidence to review and the handoff back to PjM, and §6 now requires the change-history
  record to state that result so an exit cannot be recorded without it. Finding IDs `TF-01`…`TF-05`
  in `docs/design.md` and `docs/design-review.md`, and the historical entries above, are records
  of what was said and are left as written. `docs/requirements.md` and `docs/design.md` are
  untouched.
- 0.0.9 — Windows CUDA engine build verified on CI (cross-cutting close-out, issue #106): the M2
  exit record above left one open item — that the Windows engine job had not been shown to
  configure and build `engine/` with `-DOKAKI_BACKEND_CUDA=ON`. That job configures against the
  vcpkg manifest toolchain and the Release-only `x64-windows-ci` overlay triplet, builds with
  `--config Release`, runs `ctest -C Release`, and has passed on ordinary `engine/**` changes;
  the `Engine clang-tidy gate` over the same tree stayed clean. `scripts/ci_paths.sh` gates it
  on `^engine/|^proto/|^\.github/vcpkg-triplets/`, so a `proto/**` change pulls it in as well.
  This closes the M2 exit open item and issue #106. It does **not** certify the RTX 3090 runtime
  path: the CUDA seam is compiled and linked, while device evidence stays deferred to assumption
  A-3 and PR-082. `docs/requirements.md` is untouched.
