# LLM Inference Engine Requirements Specification

**Version:** 0.0.1  
**Status:** Initial draft for review  
**Normative language:** English  
**Intended distribution:** Open-source repository  
**Supersedes:** None (initial requirements version)  

## 1. Document Control

### 1.1 Purpose

This specification defines the release requirements for a local-first large language model inference engine. It incorporates the architecture decisions accepted for the first certified backend and the corrections agreed during the CTO, Principal Software Engineer, and Escalation Engineer review of the prior working draft.

### 1.2 Language policy

- English is the only normative language for project requirements, design records, test specifications, release evidence, and public documentation.
- Community translations may be published as non-normative companion material.
- A translation shall not be used to approve a release, resolve an ambiguity, or override the English source.
- If a translation is maintained in the project repository, its status and source revision shall be stated explicitly.

This English-only policy replaces the bilingual-column proposal considered during review of the prior working draft. Acceptance tables retain an explicit Priority column, but do not duplicate normative text in another language.

### 1.3 Normative terms

The terms **shall**, **shall not**, **should**, **should not**, and **may** are interpreted as follows:

- **shall / shall not:** mandatory for the stated priority and release scope;
- **should / should not:** recommended, with a documented rationale required for deviation;
- **may:** optional.

A P0 requirement shall not use `should` as its controlling verb. If a P0 requirement cannot be made mandatory, its priority shall be changed through the project change-control process.

### 1.4 Priority classes

| Priority | Meaning | Release effect |
|---|---|---|
| P0 | Required for the first certified release | Failure blocks certification and release |
| P1 | Committed evaluation or next-phase requirement | Failure does not block the first certified release unless promoted by an approved change |
| P2 | Future candidate | Informational roadmap item only |

### 1.5 Requirement governance

| ID | Priority | Requirement |
|---|---:|---|
| DOC-001 | P0 | Every normative requirement shall have a unique, stable identifier. |
| DOC-002 | P0 | A requirement change shall update its acceptance trace, affected tests, and change history in the same pull request. |
| DOC-003 | P0 | Release approval shall use the English source revision identified by its repository commit. |
| DOC-004 | P0 | Unresolved placeholders such as `TBD`, missing hashes, or unspecified pass thresholds in a P0 certification record shall block release approval. |
| DOC-005 | P0 | Machine-readable exports shall preserve requirement ID, priority, normative text, verification method, and acceptance trace. |

## 2. Product Intent and Boundaries

### 2.1 Product goals

The product shall provide:

1. local inference on a certified single NVIDIA GPU;
2. combined GPU VRAM and host RAM execution when the model does not fit completely in VRAM;
3. deterministic admission planning before model load;
4. explicit quality-integrity policies with no silent semantic degradation;
5. OpenAI-compatible and Anthropic-compatible API surfaces through documented compatibility profiles;
6. web, CLI, and API administration;
7. actionable diagnostics, audit records, and release evidence;
8. a backend-independent core that can support later portable and multi-GPU backends.

### 2.2 First-release certified scope

The first certified configuration is:

| Area | Certified baseline |
|---|---|
| Operating system | Windows 11 x64 |
| GPU | One NVIDIA RTX 3090 with 24 GB VRAM |
| GPU runtime | NVIDIA CUDA Runtime plus cuBLASLt |
| GPU monitoring | NVML |
| CPU capability | AVX2 or later recommended |
| Host memory | 128 GB recommended |
| Storage | NVMe SSD recommended |
| Primary model container | GGUF |
| Network exposure | Loopback only |
| Active model topology | One active model instance by default |

The use of "certified" means that the exact hardware, driver, runtime, model, configuration, and test evidence are recorded in a signed certification record. It does not imply that untested combinations are unsupported by design.

### 2.3 First-release execution classes

The engine shall classify a proposed execution plan as exactly one of:

- `FULL_GPU`;
- `GPU_RAM_HYBRID`;
- `CPU_RAM`;
- `NOT_RUNNABLE`.

`IO_DEPENDENT` is reserved for a future explicitly certified NVMe-backed execution mode and shall not be reported as a certified first-release class.

### 2.4 Explicit first-release exclusions

The following items are not part of first-release certification:

- tensor parallelism;
- pipeline parallelism;
- model layer split across multiple GPUs;
- NCCL-based execution;
- multiple model instances assigned to different GPUs;
- inter-GPU peer-to-peer execution;
- automatic failover to another GPU;
- multi-node inference;
- MIG partition support;
- remote GPU execution;
- disaggregated prefill and decode;
- certified non-loopback service exposure;
- certified NVMe-dependent token generation.

The architecture shall retain extension points for these items without representing them as implemented or certified.

## 3. Architecture and Build-versus-Buy Policy

### 3.1 Component boundaries

The system shall separate the following logical areas:

- **Control Plane:** model management, admission planning, resource orchestration, runtime profiles, API compatibility, administration, monitoring, and audit;
- **Runtime Core:** model graph, tokenizer and chat templates, memory placement, KV cache, slot scheduling, continuous batching, sampling, grammar constraints, and backend abstraction;
- **Backend Adapters:** vendor- or platform-specific device control, numerical libraries, memory operations, kernels, metrics, and error translation;
- **Worker Processes:** failure-isolated model execution;
- **Persistent Stores:** model registry, staged downloads, configuration, audit records, and certification evidence.

### 3.2 Library selection order

| ID | Priority | Requirement |
|---|---:|---|
| ARC-001 | P0 | Numerical computation, device control, hardware monitoring, and future inter-device communication shall prefer vendor-supported or platform-supported libraries over project-specific implementations. |
| ARC-002 | P0 | The selection order shall be: vendor library, platform library, established standards-based open-source library, independently specified algorithm, project implementation, and custom optimized kernel. |
| ARC-003 | P0 | Vendor-specific types, errors, handles, and lifecycle rules shall be isolated inside the relevant Backend Adapter. |
| ARC-004 | P0 | The Runtime Core shall not require a vendor-specific API to represent a model, request, slot, admission decision, or quality policy. |
| ARC-005 | P0 | A custom kernel shall not be accepted unless no supported library satisfies the requirement, the target operation is measured as at least 10% of inference time, an improvement of at least 20% is demonstrated, correctness tests exist, and the maintenance obligation is approved. |
| ARC-006 | P0 | A custom-kernel approval shall identify supported GPU architectures, numerical tolerance, benchmark evidence, owner, and fallback behavior. |

## 4. Certified NVIDIA Backend

### 4.1 Backend baseline

| ID | Priority | Requirement |
|---|---:|---|
| RT-BE-001 | P0 | The first certified backend shall use NVIDIA CUDA, cuBLASLt, and NVML on a single NVIDIA GPU. |
| RT-BE-002 | P0 | The certification suite shall include an NVIDIA RTX 3090 with 24 GB VRAM. |
| RT-BE-003 | P0 | cuBLASLt shall be the default GEMM execution foundation for supported NVIDIA data types and layouts. |
| RT-BE-004 | P0 | NVML shall be the standard source for GPU UUID, memory, utilization, temperature, power, and process telemetry when those metrics are available. |
| RT-BE-005 | P0 | Startup shall validate the CUDA driver, CUDA runtime, cuBLASLt, and NVML versions against a versioned compatibility matrix. |
| RT-BE-006 | P0 | An unsupported backend operation shall not silently execute on the CPU. |
| RT-BE-007 | P0 | Backend errors shall be mapped to stable internal error codes while retaining the original vendor code in diagnostics. |
| RT-BE-008 | P0 | Worker shutdown and crash recovery shall release all process-owned GPU resources that the operating system and driver permit the process to release. |
| RT-BE-009 | P0 | Algorithm-selection results may be cached only when the cache key includes GPU UUID or architecture, driver version, runtime version, library version, operation signature, data type, layout, and workspace limit. |
| RT-BE-010 | P0 | A cached algorithm shall be rejected when any compatibility key differs. |

### 4.2 Backend interface

The backend abstraction shall provide capabilities equivalent to:

- device discovery and capability query;
- context creation and release;
- device and pinned-host allocation;
- weight mapping;
- streams and events;
- asynchronous host-to-device and device-to-host transfer;
- GEMM, attention, normalization, elementwise, KV-cache, and sampling-related operations;
- synchronization and error query;
- metrics query;
- capability reporting.

The abstraction shall permit backend-specific fast paths without reducing every backend to the least common denominator.

### 4.3 Backend Operation Capability Matrix

| ID | Priority | Requirement |
|---|---:|---|
| RT-OP-001 | P0 | The release shall contain a versioned Backend Operation Capability Matrix for every operation reachable in a certified model graph. |
| RT-OP-002 | P0 | Each matrix row shall identify operation, implementation provider, supported data types, supported quantization formats, supported GPU architectures, workspace limits, CPU fallback policy, runtime-profile behavior, numerical tolerance, performance-certification status, and diagnostic route name. |
| RT-OP-003 | P0 | The matrix shall cover at least GEMM, dequantization, RMSNorm or LayerNorm, RoPE, attention, softmax, activation, KV-cache read and write, logits processing, sampling, and required tensor transforms. |
| RT-OP-004 | P0 | Model admission shall fail before allocation if a required operation has no permitted implementation for the requested profile. |
| RT-OP-005 | P0 | `EXACT` execution shall fail rather than use a matrix route marked uncertified, semantically lossy, or disallowed. |
| RT-OP-006 | P0 | Diagnostics shall report the selected implementation route for each operation class without requiring verbose per-token logging. |
| RT-OP-007 | P0 | Matrix changes shall trigger numerical and performance regression tests for affected models and hardware profiles. |

## 5. Memory Placement and Admission

### 5.1 Memory placement

| ID | Priority | Requirement |
|---|---:|---|
| RT-MEM-001 | P0 | The engine shall support model weights split by contiguous layer boundaries between GPU VRAM and host RAM. |
| RT-MEM-002 | P0 | Layers assigned to the CPU shall execute on the CPU; the engine shall not transfer their complete weights to and from the GPU for every token as an implicit strategy. |
| RT-MEM-003 | P0 | The planner shall account for model weights, KV cache, activations, backend workspaces, CUDA context cost, pinned host memory, runtime fixed cost, display reserve, fragmentation reserve, slot count, context length, batch size, and micro-batch size. |
| RT-MEM-004 | P0 | The default GPU safety reserve shall be at least the greater of 2 GiB and 10% of physical VRAM, plus memory already committed outside the planned instance. |
| RT-MEM-005 | P0 | An administrator may increase the safety reserve without modifying the model. |
| RT-MEM-006 | P0 | A plan shall report estimated peak VRAM and RAM, reserve components, GPU-offloaded layer count, KV-cache allocation, workspace allocation, and the limiting resource. |
| RT-MEM-007 | P0 | Manual layer-offload settings shall be validated by the same admission rules as automatically selected settings. |
| RT-MEM-008 | P1 | NVMe-backed weights or expert caching shall be reported as `IO_DEPENDENT` and shall require a separate certification profile. |

### 5.2 Admission planning

| ID | Priority | Requirement |
|---|---:|---|
| RT-ADM-001 | P0 | The engine shall provide a dry-run admission operation through the management CLI and management API. |
| RT-ADM-002 | P0 | Admission input shall include immutable model metadata, runtime profile, hardware snapshot, current resource use, KV-cache policy, slot configuration, context limit, and backend capability matrix revision. |
| RT-ADM-003 | P0 | Admission output shall include execution class, selected backend, placement, estimated VRAM and RAM, slot count, context limit, quality-impact decisions, warnings, and an immutable plan digest. |
| RT-ADM-004 | P0 | Applying a plan shall revalidate resources and compatibility when the hardware snapshot, software versions, model revision, or relevant configuration has changed. |
| RT-ADM-005 | P0 | A plan shall be rejected if its digest does not match the inputs used at apply time. |
| RT-ADM-006 | P0 | Model load shall not begin until admission succeeds. |
| RT-ADM-007 | P0 | Changing slot count, context limit, KV-cache format, offload count, or backend route shall invalidate the previous admission result. |
| RT-ADM-008 | P0 | Admission failure shall identify the limiting resource and at least one safe remediation when a safe remediation exists. |

## 6. Quality Integrity and Runtime Profiles

### 6.1 Runtime profiles

The first release shall define the following profiles:

| Profile | Normative behavior |
|---|---|
| `EXACT` | Reject execution if requested model semantics, context, precision policy, and certified operation routes cannot be preserved. |
| `PERFORMANCE` | Change placement or caching only when model semantics and approved numerical tolerances remain unchanged. |
| `CAPACITY` | Permit slower RAM-backed placement while preserving model semantics and reporting the expected performance effect. |
| `BEST_EFFORT` | Permit only administrator-approved changes from a versioned allowlist and disclose every effective change before execution. |
| `MANUAL` | Use explicit administrator placement values after full admission validation. |

### 6.2 Quality requirements

| ID | Priority | Requirement |
|---|---:|---|
| RT-QI-001 | P0 | The engine shall not silently replace the requested model, omit layers, reduce MoE expert count, change expert top-k, change router semantics, reduce context length, lower KV-cache precision, change model quantization, or use a draft model as the target model. |
| RT-QI-002 | P0 | `EXACT` shall reject a request when any requested invariant cannot be preserved. |
| RT-QI-003 | P0 | `PERFORMANCE` and `CAPACITY` shall preserve model identity, graph semantics, tokenizer, chat template, context limit requested within the admitted maximum, and certified numerical policy. |
| RT-QI-004 | P0 | The `BEST_EFFORT` allowlist shall enumerate each mutable field, permitted range, approver, rationale, expiration, and affected API behavior. |
| RT-QI-005 | P0 | Model substitution, layer omission, expert-count reduction, expert top-k changes, and router-semantic changes shall never be allowlist entries. |
| RT-QI-006 | P0 | Before `BEST_EFFORT` execution, the engine shall return the proposed changes and require request-level or policy-level authorization. |
| RT-QI-007 | P0 | Every response executed with an effective change shall include `effective_runtime_profile` and `fallback_decisions` in the response metadata or documented equivalent. |
| RT-QI-008 | P0 | Every `BEST_EFFORT` decision shall be recorded in the audit log with request ID, policy revision, before and after values, reason, and actor. |
| RT-QI-009 | P0 | A fallback not present in the approved allowlist shall fail closed. |

## 7. Serving, Scheduling, and Backpressure

| ID | Priority | Requirement |
|---|---:|---|
| RT-SRV-001 | P0 | The server shall support streaming token generation. |
| RT-SRV-002 | P0 | The server shall manage a bounded KV cache and shall include the KV-cache allocation in admission. |
| RT-SRV-003 | P0 | The server shall support multiple inference slots and basic continuous batching. |
| RT-SRV-004 | P0 | The configured request queue shall be bounded; an unbounded queue is prohibited. |
| RT-SRV-005 | P0 | The default queue capacity shall be 128 requests and shall be configurable within a documented safe range. |
| RT-SRV-006 | P0 | The default queue wait timeout shall be 30 seconds and shall be configurable. |
| RT-SRV-007 | P0 | Requests shall be scheduled fairly using FIFO within a priority class, with starvation prevention for older requests. |
| RT-SRV-008 | P0 | When capacity is exhausted, the API shall return a structured overload response with a stable error code, HTTP 429 where applicable, and `Retry-After` when an estimate is available. |
| RT-SRV-009 | P0 | A cancelled request shall be removed from the queue or active batch and its releasable resources reclaimed within two seconds. |
| RT-SRV-010 | P0 | Changing the number of slots shall require a new admission decision before new work is accepted. |
| RT-SRV-011 | P0 | Queue depth, queue wait time, active slots, batch composition, cancellation count, timeout count, and overload count shall be observable. |
| RT-SRV-012 | P0 | Backpressure behavior shall be identical for streaming and non-streaming requests up to protocol-specific response formatting. |

## 8. Model Acquisition and Registration

| ID | Priority | Requirement |
|---|---:|---|
| RT-MOD-001 | P0 | A model source reference shall resolve to an immutable revision before download begins. |
| RT-MOD-002 | P0 | Before download, the engine shall evaluate expected size, available capacity, supported format, declared license metadata, and authentication requirements. |
| RT-MOD-003 | P0 | Downloads shall use a staging area that is not visible as a ready model. |
| RT-MOD-004 | P0 | Interrupted downloads shall either resume safely from verified boundaries or restart without exposing partial content. |
| RT-MOD-005 | P0 | Every acquired file shall be verified by SHA-256 or a stronger approved digest before registration. |
| RT-MOD-006 | P0 | Registration shall be atomic: a model shall become `READY` only after all required files, digests, metadata, tokenizer assets, chat templates, and manifest data are committed. |
| RT-MOD-007 | P0 | Remote model code execution, including behavior equivalent to `trust_remote_code`, shall remain disabled. |
| RT-MOD-008 | P0 | A failed or terminated acquisition shall leave either a resumable, internally consistent staging record or a removable failed record; it shall not create a `READY` model. |
| RT-MOD-009 | P0 | Stale staging content shall be discoverable, age-limited, and removable through an audited maintenance operation. |
| RT-MOD-010 | P0 | Gated models shall require explicit credentials and acceptance by the operator; credentials shall not be written to logs, manifests, or diagnostic bundles. |
| RT-MOD-011 | P0 | The ready manifest shall record source URL, immutable revision, file digests, format, quantization, tokenizer identity, chat-template identity, license metadata, acquisition time, and tool version. |
| RT-MOD-012 | P0 | Model load, unload, alias change, and deletion shall be audited. |

## 9. API Compatibility and Administration

### 9.1 Inference APIs

| ID | Priority | Requirement |
|---|---:|---|
| RT-API-001 | P0 | The product shall provide a documented OpenAI Chat Completions compatibility profile. |
| RT-API-002 | P0 | The product shall provide a documented OpenAI Responses compatibility profile. |
| RT-API-003 | P0 | The product shall provide a documented Anthropic Messages compatibility profile. |
| RT-API-004 | P0 | Each compatibility profile shall list supported fields, ignored fields, rejected fields, streaming events, finish reasons, error mappings, tool-call behavior, and version tested. |
| RT-API-005 | P0 | An unsupported field that can change semantics shall produce a structured error and shall not be silently ignored. |
| RT-API-006 | P0 | Requests and responses shall carry a correlation identifier. |
| RT-API-007 | P0 | Streaming cancellation shall propagate to the scheduler and worker. |
| RT-API-008 | P0 | Grammar or JSON Schema constraints shall either be enforced as documented or rejected before generation. |

### 9.2 Administration

| ID | Priority | Requirement |
|---|---:|---|
| RT-ADMGT-001 | P0 | The product shall provide a web administration interface, management CLI, and management API for the certified feature set. |
| RT-ADMGT-002 | P0 | Administrators shall be able to inspect admission plans, load and unload models, switch aliases, manage runtime profiles, inspect health, and export diagnostics. |
| RT-ADMGT-003 | P0 | Destructive or security-sensitive operations shall require explicit confirmation or an equivalent non-interactive force flag. |
| RT-ADMGT-004 | P0 | Management operations shall return stable status and error codes suitable for automation. |
| RT-ADMGT-005 | P0 | The management API shall be separable from the inference API in configuration and future network policy. |

## 10. Security Boundary

| ID | Priority | Requirement |
|---|---:|---|
| SEC-001 | P0 | A certified profile shall bind inference and management services only to loopback addresses by default. |
| SEC-002 | P0 | Any attempt to bind a certified profile to a non-loopback address shall fail closed. |
| SEC-003 | P0 | Non-loopback operation, if present in the first release, shall be labeled experimental and uncertified in configuration, startup output, diagnostics, and support bundles. |
| SEC-004 | P0 | Experimental non-loopback startup shall require an explicit enable flag plus configured authentication, TLS, origin policy, rate limiting, management-plane separation, and audit logging; an incomplete configuration shall fail closed. |
| SEC-005 | P0 | Secrets shall not be written to application logs, audit logs, crash reports, model manifests, or exported diagnostic bundles. |
| SEC-006 | P0 | Model files and configuration shall be treated as untrusted input and parsed with bounded resource use. |
| SEC-007 | P0 | The service shall reject path traversal, archive traversal, and symbolic-link escape from approved model and staging roots. |
| SEC-008 | P0 | Administrative changes shall identify the actor, operation, target, result, and timestamp in an append-oriented audit record. |
| SEC-009 | P1 | Certified non-loopback support shall require a separate threat model, penetration test, deployment guide, and acceptance profile. |

## 11. Compatibility and Failure Safety

| ID | Priority | Requirement |
|---|---:|---|
| RT-COMP-001 | P0 | The project shall maintain a machine-readable compatibility matrix for certified GPU, driver, CUDA runtime, cuBLASLt, NVML, operating system, and engine versions. |
| RT-COMP-002 | P0 | If startup detects an uncertified driver or runtime combination, model load shall fail closed. |
| RT-COMP-003 | P0 | In the failed-closed compatibility state, the Core, management CLI, health endpoint, and diagnostics shall remain available without enabling inference. |
| RT-COMP-004 | P0 | The diagnostic message shall state detected versions, expected versions or ranges, compatibility-record revision, and remediation steps. |
| RT-COMP-005 | P0 | A compatibility override shall be available only in a developer mode, shall invalidate all certification claims for that run, and shall be audited. |
| RT-COMP-006 | P0 | Backend worker failure shall not terminate the Control Plane. |
| RT-COMP-007 | P0 | After worker failure, in-flight requests shall receive a stable structured error and no request shall be reported as successful unless its response completed. |
| RT-COMP-008 | P0 | The service shall expose degraded and not-ready states distinctly from healthy. |

## 12. Observability and Diagnostics

| ID | Priority | Requirement |
|---|---:|---|
| OBS-001 | P0 | Metrics shall include request counts, errors, TTFT, inter-token latency, decode throughput, queue depth, queue wait, active slots, batch size, model state, VRAM, RAM, GPU utilization, temperature, power, and worker restarts. |
| OBS-002 | P0 | Metrics shall distinguish model alias from immutable model revision. |
| OBS-003 | P0 | Logs shall include timestamp, severity, component, correlation ID where applicable, stable event code, and human-readable message. |
| OBS-004 | P0 | A diagnostic bundle shall include software versions, compatibility decision, hardware fingerprint, backend operation routes, runtime profile, effective fallbacks, relevant configuration with secrets redacted, recent errors, and bounded metrics history. |
| OBS-005 | P0 | Diagnostic collection shall be bounded in time and size and shall not require a functioning inference worker. |
| OBS-006 | P0 | Timestamps shall use an unambiguous format with time-zone information. |

## 13. Performance Certification

### 13.1 Certification profile record

A release shall contain at least one approved `PerformanceCertificationProfile` with these populated fields:

```yaml
profile_id: string
engine_commit: git-commit
model_source: immutable-url-or-repository
model_revision: immutable-commit-or-version
model_files:
  - path: string
    sha256: hex
gguf_quantization: string
tokenizer_revision: string
chat_template_digest: sha256
operating_system: exact-build
gpu_model: exact-model
gpu_uuid_redacted_or_hashed: string
driver_version: string
cuda_runtime_version: string
cublaslt_version: string
nvml_version: string
cpu_model: string
host_ram_bytes: integer
power_limit_watts: number
temperature_policy: string
runtime_profile: EXACT
execution_class: FULL_GPU-or-GPU_RAM_HYBRID
context_limit_tokens: integer
input_tokens: integer
output_tokens: integer
slots: integer
queue_capacity: integer
cold_definition: string
warm_definition: string
warmup_runs: integer
measured_runs: integer
exclusion_rules: string
thresholds: object
owner: string
reviewer: string
approval_date: ISO-8601
artifact_hash: sha256
```

### 13.2 Initial proposed performance gate

The following thresholds are the proposed minimum release gate for the RTX 3090 baseline. The final certification profile shall select a dense 7B-to-9B GGUF model, pin its immutable revision and file digest, and use Q4_K_M or an approved equivalent. Release approval is blocked until those exact values replace the profile placeholders.

Test workload unless the approved profile is stricter:

- 512 input tokens;
- 128 generated tokens;
- `EXACT` profile;
- no prompt-prefix cache hit;
- five warm-up runs followed by at least 30 measured runs;
- no excluded run except under a predeclared exclusion rule;
- metrics reported for TTFT p50 and p95, decode TPS p05, p50, and p95, inter-token latency p95, peak VRAM, and peak RAM.

| Execution mode | Slots | TTFT p95 | Decode TPS p50 | Decode TPS p05 | Additional gate |
|---|---:|---:|---:|---:|---|
| `FULL_GPU`, warm | 1 | <= 2.0 s | >= 25 tokens/s | >= 20 tokens/s | Inter-token latency p95 <= 50 ms |
| `FULL_GPU`, warm | 4 | <= 4.0 s | Aggregate >= 45 tokens/s | Per request >= 8 tokens/s | No request starvation |
| `GPU_RAM_HYBRID`, warm | 1 | <= 5.0 s | >= 8 tokens/s | >= 5 tokens/s | Plan shall report offloaded layers |

These values are an initial Version 0.0.1 proposal, not a claim about an existing implementation. A change to a threshold shall use an approved architecture or product decision record, preserve historical results, and state whether the change strengthens or weakens the gate.

### 13.3 Performance requirements

| ID | Priority | Requirement |
|---|---:|---|
| NFR-P-001 | P0 | CLI control operations that do not wait for model load, model download, or backend execution shall complete within 200 ms at p95 on the certified system. |
| NFR-P-002 | P0 | The release shall pass every threshold in its approved Performance Certification Profile. |
| NFR-P-003 | P0 | Performance tests shall record cold and warm results separately. |
| NFR-P-004 | P0 | Performance evidence shall include raw per-run data and the calculation method for every percentile. |
| NFR-P-005 | P0 | When no model is loaded, the management CLI shall display engine and model status within 10 seconds. |
| NFR-P-006 | P0 | Monitoring enabled at the default interval shall add no more than 3% to median decode time relative to the same workload with optional monitoring disabled. |
| NFR-P-007 | P0 | The admission dry run shall complete within 10 seconds for a local, already indexed model manifest. |
| NFR-P-008 | P0 | Performance results shall be invalid if thermal throttling, an unapproved power limit, background GPU workload, or compatibility override occurred. |
| NFR-P-009 | P0 | The test report shall record temperature, power, clock behavior, and background-load checks. |

## 14. Reliability and Endurance

| ID | Priority | Requirement |
|---|---:|---|
| NFR-R-001 | P0 | The certified configuration shall complete an eight-hour mixed streaming workload without an unexpected Control Plane termination. |
| NFR-R-002 | P0 | Unexpected worker restarts during the endurance test shall be zero. |
| NFR-R-003 | P0 | Unplanned GPU out-of-memory events during the endurance test shall be zero; an intentionally injected OOM shall be labeled and excluded only from this count. |
| NFR-R-004 | P0 | The endurance-test request success rate shall be at least 99.9%, excluding only explicitly injected failures. |
| NFR-R-005 | P0 | After the first steady-state hour, process RAM and allocated VRAM growth shall not exceed the greater of 256 MiB or 2% of the corresponding steady-state value without a documented cache explanation and bounded maximum. |
| NFR-R-006 | P0 | Median decode TPS in the final hour shall not degrade by more than 5% from the first steady-state hour. |
| NFR-R-007 | P0 | End-to-end latency p95 in the final hour shall not degrade by more than 10% from the first steady-state hour under an equivalent workload. |
| NFR-R-008 | P0 | No request shall remain queued beyond the configured queue timeout. |
| NFR-R-009 | P0 | The engine shall complete 100 sequential load-and-unload cycles without unreclaimed monotonic VRAM growth, registry corruption, or Control Plane restart. |
| NFR-R-010 | P0 | Recovery tests shall include worker crash, model-load failure, invalid model, incompatible runtime, queue overload, client cancellation, and interrupted acquisition. |

## 15. Portable Backend Evaluation

| ID | Priority | Requirement |
|---|---:|---|
| RT-PORT-001 | P1 | Windows ML and ONNX Runtime shall be evaluated as the Windows Portable Backend. |
| RT-PORT-002 | P1 | The Runtime Core shall not depend directly on detailed DirectML resource-management semantics. |
| RT-PORT-003 | P1 | DirectML shall be evaluated primarily as an ONNX Runtime execution provider. |
| RT-PORT-004 | P1 | The Portable Backend shall have a separate capability matrix and certification status from the NVIDIA Backend. |
| RT-PORT-005 | P1 | Unsupported model, API, context, streaming, KV-cache, grammar, and tool-call features shall be disclosed before execution. |
| RT-PORT-006 | P1 | Evaluation shall compare numerical output, TTFT, decode throughput, memory use, model-conversion success, tokenizer behavior, and API behavior against the certified NVIDIA Backend. |
| RT-PORT-007 | P1 | Evaluation shall include CPU, DirectML, and available vendor execution providers without claiming equivalence before evidence is approved. |

## 16. Multi-GPU Roadmap Constraints

| ID | Priority | Requirement |
|---|---:|---|
| RT-MGPU-001 | P1 | Multi-GPU execution shall remain outside first-release certification. |
| RT-MGPU-002 | P1 | Adding multi-GPU support shall not require changing the public semantics of model identity, runtime profile, admission result, request, response, or audit record. |
| RT-MGPU-003 | P1 | A future inventory phase shall discover multiple GPUs by stable identity, expose per-GPU metrics, and allow enable, disable, and single-GPU assignment without splitting one model instance. |
| RT-MGPU-004 | P2 | A future placement phase may assign different model instances to different GPUs. |
| RT-MGPU-005 | P2 | A future model-split phase shall separately certify layer split, peer-to-peer transfer, NCCL use, heterogeneous GPU placement, and pipeline imbalance. |
| RT-MGPU-006 | P2 | Future advanced phases may evaluate tensor parallelism, pipeline parallelism, replicas, disaggregated prefill and decode, and multiple nodes. |

## 17. Open-Source, Reference, and Supply-Chain Policy

### 17.1 Independent specification policy

| ID | Priority | Requirement |
|---|---:|---|
| REF-001 | P0 | External projects may be studied for public design concepts, public documentation, algorithms, external behavior, and benchmark methodology. |
| REF-002 | P0 | Project implementation shall not copy source code, internal identifiers, class structure, function structure, file layout, or documentation expression from a reference unless the reuse is explicitly approved under its license and recorded as a dependency or derived work. |
| REF-003 | P0 | Engineering decisions shall be based on this project's requirements, design records, interfaces, and tests rather than an unrecorded external implementation. |
| REF-004 | P0 | Every reference used in an implementation decision shall have a Reference Record containing canonical URL, immutable commit or version, license at that revision, review date, reviewed materials, design topics, reuse classification, and related decision records. |
| REF-005 | P0 | A reference shall not be labeled MIT, permissive, compatible, or reusable until the exact URL, revision, and license are verified. |
| REF-006 | P0 | Candidate references without a complete Reference Record shall not be used to approve implementation or release decisions. |
| REF-007 | P0 | Comparative references, including Strata, shall be recorded by exact product or repository identity and reviewed version rather than name alone. |
| REF-008 | P0 | Academic algorithms shall cite the paper or public specification and shall define independent correctness and performance tests. |

Candidate projects discussed during design exploration shall be described only as **candidate references subject to REF-004 through REF-006 verification**. No license conclusion is made by this document.

### 17.2 Runtime library and dependency inventory

| ID | Priority | Requirement |
|---|---:|---|
| OSS-001 | P0 | The public repository shall contain an OSI-approved project license before the first public release. |
| OSS-002 | P0 | The release shall generate a Software Bill of Materials for distributed source and binaries. |
| OSS-003 | P0 | The release shall include all required third-party notices and license texts. |
| OSS-004 | P0 | A Runtime Library Record shall identify library name, vendor, version, source URL, binary source, license, redistribution terms, runtime and driver dependencies, supported devices, minimum driver, package digest, notice requirement, and SBOM component ID. |
| OSS-005 | P0 | A library shall not be bundled when its redistribution terms are unknown or incompatible with the distribution. |
| OSS-006 | P0 | The preferred distribution order shall be: use an operating-system or driver-provided library, require an official runtime installation, bundle only a verified redistributable runtime, and reject unverified bundling. |
| OSS-007 | P0 | Dependency updates shall trigger license, vulnerability, compatibility, numerical, and performance review appropriate to the changed component. |
| OSS-008 | P0 | Build instructions shall identify every non-open-source SDK or redistributable needed to reproduce a supported binary. |

## 18. Release Evidence

| ID | Priority | Requirement |
|---|---:|---|
| REL-001 | P0 | Every certification artifact shall identify its owner, reviewer, approval date, environment fingerprint, artifact digest, evidence retention period, and `superseded_by` relationship when applicable. |
| REL-002 | P0 | Release evidence shall include requirement results, acceptance-scenario results, raw performance data, endurance data, compatibility matrix revision, operation matrix revision, SBOM, third-party notices, and known limitations. |
| REL-003 | P0 | Evidence shall be immutable after approval; corrections shall create a superseding artifact with a documented reason. |
| REL-004 | P0 | Evidence shall be retained for at least 24 months or two supported minor release lines, whichever is longer. |
| REL-005 | P0 | A release shall not claim certification when any P0 result is missing, failed, waived without authority, or produced under developer compatibility override. |
| REL-006 | P0 | The release manifest shall bind the source commit, build artifacts, model certification artifacts, test evidence, and documentation revision by digest. |

## 19. Acceptance Scenarios

| ID | Scenario | Pass condition | Priority |
|---|---|---|---:|
| AC-001 | Certified startup | The engine starts on the recorded Windows 11 and RTX 3090 profile, validates all runtime versions, identifies the GPU by UUID, and reaches ready state without compatibility override. | P0 |
| AC-002 | Incompatible runtime | An uncertified driver or runtime combination prevents model load while leaving health, CLI, and diagnostics available with actionable remediation. | P0 |
| AC-003 | Full-GPU admission and inference | Dry-run and apply produce `FULL_GPU`; the exact model loads, streams output, and stays within the admitted VRAM bound and approved numerical tolerance. | P0 |
| AC-004 | GPU/RAM hybrid inference | Dry-run and apply produce `GPU_RAM_HYBRID`; contiguous placement, memory estimates, and reported offloaded layers match observed execution within the documented tolerance. | P0 |
| AC-005 | CPU/RAM execution | A supported model admitted as `CPU_RAM` executes without an undisclosed GPU dependency or silent quality change. | P0 |
| AC-006 | Admission rejection | An impossible plan returns `NOT_RUNNABLE` before model allocation and identifies the limiting resource and safe remediation where available. | P0 |
| AC-007 | Quality integrity | Requests that would require a prohibited semantic change fail under `EXACT`; approved `BEST_EFFORT` changes are disclosed, authorized, returned in metadata, and audited. | P0 |
| AC-008 | Operation coverage | Every operation in the certified graph maps to a certified capability-matrix route, and diagnostics report the selected route. | P0 |
| AC-009 | API compatibility | The documented OpenAI and Anthropic compatibility profiles pass request, streaming, cancellation, error, finish-reason, and tool-call conformance tests. | P0 |
| AC-010 | Queue overload and fairness | The bounded queue rejects excess work with the documented overload response, honors timeout and cancellation, and shows no starvation in the fairness test. | P0 |
| AC-011 | Atomic model registration | Interrupted and resumed acquisitions never expose partial models; digest verification and atomic registration produce exactly one complete `READY` manifest. | P0 |
| AC-012 | Loopback security boundary | The certified profile binds only to loopback, rejects non-loopback binding, redacts secrets, and blocks path or archive escape from approved roots. | P0 |
| AC-013 | Worker failure isolation | An injected worker crash returns stable errors for affected requests, preserves the Control Plane, releases recoverable resources, and permits controlled restart. | P0 |
| AC-014 | Lifecycle repetition | One hundred model load-and-unload cycles complete without registry corruption, Control Plane restart, or monotonic VRAM growth. | P0 |
| AC-015 | Performance and endurance | The approved certification profile passes the TTFT, decode, memory, eight-hour reliability, leak, degradation, success-rate, latency, and queue gates. | P0 |
| AC-016 | Portable Backend evaluation | Windows ML and ONNX Runtime evaluation records capability gaps, provider behavior, model conversion, numerical differences, performance, and memory use without claiming certification. | P1 |
| AC-017 | Multi-GPU extension boundary | A design and interface test demonstrates that future multi-GPU capabilities can be added without changing public model, profile, admission, request, response, or audit semantics. | P1 |
| AC-018 | Release and OSS evidence | The release manifest binds source, binaries, tests, matrices, SBOM, notices, dependency records, approvals, and retention metadata, with no unresolved P0 placeholder. | P0 |

## 20. Verification Matrix

| Requirement family | Primary verification |
|---|---|
| `DOC-*` | Documentation lint, schema validation, pull-request policy test |
| `ARC-*` | Architecture review, dependency review, benchmark evidence |
| `RT-BE-*`, `RT-OP-*` | Backend integration tests, numerical tests, fault injection, diagnostic inspection |
| `RT-MEM-*`, `RT-ADM-*` | Planner unit tests, measured memory tests, admission/apply race tests |
| `RT-QI-*` | Policy tests, negative tests, response metadata and audit inspection |
| `RT-SRV-*` | Load, fairness, timeout, overload, cancellation, and observability tests |
| `RT-MOD-*` | Acquisition interruption, digest, atomicity, cleanup, and credential-redaction tests |
| `RT-API-*` | Protocol conformance and compatibility-profile tests |
| `SEC-*` | Configuration-negative tests, threat review, secret scan, path traversal tests |
| `RT-COMP-*` | Version-matrix tests and worker-failure injection |
| `OBS-*` | Metric, log, bundle, redaction, size, and timeout tests |
| `NFR-P-*` | Reproducible benchmark suite and raw-data validation |
| `NFR-R-*` | Eight-hour endurance and repeated lifecycle tests |
| `REF-*`, `OSS-*` | Reference-record audit, license review, SBOM and notice validation |
| `REL-*` | Release-manifest schema and digest verification |

## 21. Review-Finding Traceability

| Review finding | Version 0.0.1 disposition |
|---|---|
| R1-01: P0 requirements used `should` | NFR-P-001 and NFR-P-005 are mandatory `shall` requirements; Section 1.3 prohibits advisory controlling verbs for P0. |
| R1-02: Acceptance table column mismatch | Section 19 uses explicit Scenario, Pass condition, and Priority columns. English-only publication removes the obsolete duplicate translation column. |
| R1-03: Missing end-to-end performance gate | Section 13 defines the certification record, workload, percentile reporting, and proposed absolute TTFT and TPS thresholds. |
| R1-04: Non-loopback security boundary undefined | Section 10 limits certification to loopback and makes incomplete non-loopback configuration fail closed. |
| R1-05: Model acquisition and atomic registration incomplete | Section 8 defines immutable revision resolution, staging, resume, digest verification, atomic readiness, cleanup, gated access, and remote-code prohibition. |
| R1-06: Backend non-GEMM coverage undefined | Section 4.3 requires an operation-level capability matrix and diagnostic route reporting. |
| R2-01: Continuous-batching overload behavior undefined | Section 7 defines bounded queues, timeout, fairness, overload response, cancellation deadline, and re-admission. |
| R2-02: `BEST_EFFORT` change scope undefined | Section 6 defines a versioned allowlist, immutable prohibitions, authorization, response metadata, and audit. |
| R2-03: Uncertified driver/runtime state undefined | Section 11 fails model load closed while preserving health, CLI, and diagnostics; override invalidates certification. |
| R2-04: Reference licenses asserted before verification | Section 17 uses candidate status until canonical URL, revision, and license are recorded and verified. |
| R3-01: Endurance pass condition too weak | Section 14 adds worker restart, OOM, success-rate, memory-growth, throughput-degradation, latency, and queue gates. |
| R3-02: Release-evidence ownership and retention missing | Section 18 defines owner, reviewer, approval, fingerprint, digest, retention, and supersession. |
| R3-03: English/Japanese synchronization risk | Section 1.2 makes English the only normative project language; translations are explicitly non-normative and revision-bound. |

## 22. Roadmap

### Phase 1: First certification

- Windows 11 x64;
- one NVIDIA RTX 3090;
- CUDA Runtime, cuBLASLt, and NVML;
- GGUF;
- VRAM plus host RAM;
- certified operation matrix;
- admission planning;
- exact quality policy;
- bounded continuous batching;
- documented OpenAI and Anthropic compatibility profiles;
- loopback-only certified service.

### Phase 2: Inventory and portable evaluation

- multi-GPU inventory without model splitting;
- Windows ML and ONNX Runtime Portable Backend evaluation;
- DirectML as an evaluated execution provider;
- broader CPU and hardware-provider evaluation.

### Phase 3: Multi-instance and vendor expansion

- different model instances assigned to different GPUs;
- AMD ROCm/HIP evaluation;
- Intel oneAPI evaluation;
- Apple Metal evaluation;
- backend-specific certification profiles.

### Phase 4: Model split and advanced optimization

- multi-GPU layer split;
- peer-to-peer and NCCL evaluation;
- heterogeneous GPU placement;
- tensor and pipeline parallelism;
- custom kernels only under ARC-005 and ARC-006;
- NVMe-dependent execution and MoE expert caching under separate certification.

## 23. Approval Conditions for Version 0.0.1

Version 0.0.1 may move from draft to approved only when:

1. the exact certification model, immutable revision, file digests, and tokenizer/chat-template identities are populated;
2. the proposed performance thresholds are accepted or replaced through an approved decision record;
3. the Backend Operation Capability Matrix is complete for the certified model graph;
4. all P0 requirements map to executable tests or auditable reviews;
5. all P0 acceptance scenarios pass on the certified environment;
6. the compatibility matrix, SBOM, third-party notices, and Runtime Library Records are complete;
7. release evidence has an owner, reviewer, approval date, artifact digest, and retention period;
8. no P0 placeholder, unapproved waiver, or developer compatibility override remains.

## Appendix A. Required Record Shapes

### A.1 Reference Record

```yaml
reference_id: string
canonical_url: url
name: string
category: candidate-open-source | comparative | academic | standard
reviewed_revision: immutable-commit-or-version
license_at_revision: SPDX-or-reviewed-text
reviewed_at: ISO-8601
reviewed_materials: [string]
design_topics: [string]
code_copied: false
identifiers_copied: false
document_text_copied: false
independent_specification_created: true
related_decisions: [string]
reviewer: string
```

### A.2 Runtime Library Record

```yaml
library_name: string
vendor: string
version: string
source_url: url
binary_source: string
license_type: string
redistributable: boolean
redistribution_terms: string
runtime_dependency: string
driver_dependency: string
supported_devices: [string]
minimum_driver_version: string
package_sha256: hex
export_control_notes: string
notice_required: boolean
sbom_component_id: string
reviewer: string
reviewed_at: ISO-8601
```

### A.3 Admission Result

```yaml
plan_id: string
plan_digest: sha256
model_revision: immutable-id
runtime_profile: EXACT | PERFORMANCE | CAPACITY | BEST_EFFORT | MANUAL
execution_class: FULL_GPU | GPU_RAM_HYBRID | CPU_RAM | NOT_RUNNABLE
backend: string
hardware_snapshot_digest: sha256
capability_matrix_revision: string
gpu_layers: integer
cpu_layers: integer
estimated_peak_vram_bytes: integer
estimated_peak_ram_bytes: integer
kv_cache_bytes: integer
workspace_bytes: integer
slots: integer
context_limit_tokens: integer
quality_changes: [object]
warnings: [object]
limiting_resource: string | null
created_at: ISO-8601
```

### A.4 Release Evidence Record

```yaml
evidence_id: string
release_version: string
source_commit: git-commit
environment_fingerprint: sha256
artifact_hash: sha256
requirement_result_set: sha256
acceptance_result_set: sha256
performance_result_set: sha256
endurance_result_set: sha256
compatibility_matrix_revision: string
operation_matrix_revision: string
sbom_digest: sha256
third_party_notices_digest: sha256
owner: string
reviewer: string
approval_date: ISO-8601
retention_until: ISO-8601
superseded_by: string | null
```

## Appendix B. Incorporated Review Outcomes

- Converted ambiguous P0 performance statements to mandatory requirements.
- Repaired the acceptance-table structure and retained explicit priorities.
- Added a reproducible Performance Certification Profile and proposed absolute release thresholds.
- Restricted first-release certification to loopback networking and defined fail-closed non-loopback behavior.
- Added the Backend Operation Capability Matrix.
- Added complete model acquisition and atomic registration requirements.
- Added bounded queue, fairness, timeout, cancellation, and overload requirements.
- Constrained `BEST_EFFORT` with a versioned allowlist, disclosure, authorization, and audit.
- Defined the safe state for uncertified driver and runtime combinations.
- Removed unverified license assertions from candidate reference classifications.
- Strengthened endurance criteria with failure, leak, degradation, latency, and queue gates.
- Added ownership, integrity, supersession, and retention requirements for release evidence.
- Adopted English as the sole normative language for the open-source project.
