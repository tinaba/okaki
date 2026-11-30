# Basic Design Review Record — design.md v0.0.1 → v0.0.2

**Normative language:** English (per requirements §1.2)  
**Design reviewed:** `docs/design.md` v0.0.1 (Principal Software Engineer draft)  
**Process:** Round 1 — independent review by each role. Round 2 — every finding is discussed by the roles *other than* the raiser; the Principal Software Engineer adjudicates each finding on its **technical validity**, not on seniority. Design changes are applied to `design.md` v0.0.2 and traced here.

**Severity:** S1 critical (blocks approval) · S2 major (must address or record decision) · S3 minor · S4 observation  
**Disposition:** `ACCEPT` (design changed) · `PARTIAL` (accepted with scope/version qualification) · `REJECT` (with recorded rationale)

## Summary table

| ID | Raised by | Severity | Topic | Disposition | Design change (§ of v0.0.2) |
|---|---|---:|---|---|---|
| TF-01 | Technical Fellow | S2 | Control-plane↔engine version skew | ACCEPT | §5.3 handshake, App. A, §14.1 |
| TF-02 | Technical Fellow | S1 | Chat-template subset may degrade quality silently | ACCEPT | §7.3 fail-closed + template matrix |
| TF-03 | Technical Fellow | S2 | Auto-restart masks degrading GPU | ACCEPT | §2.4, §10.1, §10.2 |
| TF-04 | Technical Fellow | S3 | Web console must stay logic-free | ACCEPT | §2.1, §D3, §14.2 parity |
| TF-05 | Technical Fellow | S2 | Move tokenizer/template to control plane | REJECT | — (rationale recorded) |
| EE-01 | Escalation Engineer | S1 | Diagnostics must work with a dead engine | ACCEPT | §3.1, §11.3, App. A Snapshot |
| EE-02 | Escalation Engineer | S2 | Restart storms flood support | ACCEPT (with TF-03) | §10.2 |
| EE-03 | Escalation Engineer | S2 | Display-reserve drift on Windows session events | PARTIAL (P1) | §10.1 new row |
| EE-04 | Escalation Engineer | S3 | Error codes need KB convention | ACCEPT | §5.1 errors.yaml |
| EE-05 | Escalation Engineer | S3 | Audit log integrity/tamper evidence | PARTIAL (P1) | §9 note |
| PM-01 | Product Manager | S2 | Gated-model credential & consent UX | ACCEPT (clarified) | §8 step 2, §12 |
| PM-02 | Product Manager | S2 | User-facing config presets | PARTIAL (expanded-values rule) | §12 |
| PM-03 | Product Manager | S3 | Admission view must explain "why" | ACCEPT | §D3 |
| PM-04 | Product Manager | S2 | Certification/override status visibility | ACCEPT | §9, §11.3, §D3 |
| PM-05 | Product Manager | S2 | Ship faster by forking llama.cpp | REJECT | — (rationale + alternative recorded) |

## Findings, discussion, and adjudication

### TF-01 — Protocol handshake and version-skew policy (S2)

> **TF:** `okakid` (Rust) and `okaki-engine` (C++) are separate binaries built on different toolchains. Nothing in v0.0.1 defines what happens when a user updates one but not the other, or runs a developer install with a dev-built engine. gRPC will fail with cryptic unknown-field or unimplemented-service errors at exactly the worst moment (mid-session). The design needs an explicit connect-time contract.

- **EE (support view):** Agrees strongly. Mixed-version installs are a classic escalation source — tickets arrive with "engine won't load model" and the root cause is a dev-mode `PATH` accident. A named error code with the two build versions in the message halves that triage time. Insists the error must be reachable **even when the engine refuses to start**.
- **PM (product view):** The MSI ships all three binaries together, so end users rarely see this. But developer/community installs are a target audience for this open-source project; do not solve it only in the installer. Proposes also stamping the version pair into the diagnostic bundle header.
- **Adjudication (Principal):** Finding is valid: the interface is cross-language and cross-process, and the requirements already mandate fail-closed behavior for *software* compatibility (RT-COMP-001/002 generalizes naturally here). Accepted.
- **Disposition:** ACCEPT. v0.0.2 §5.3: connect-time handshake (proto major.minor + capability bitmap + build version), fail-closed `OKK-CPV-0001` with both versions; single `proto/` schema with CI descriptor-drift check (§14.1); version pair recorded in bundles (§11.3).

### TF-02 — Bounded Jinja subset can silently corrupt chat encoding (S1)

> **TF:** Chat templates in GGUF are arbitrary Jinja. A "bounded subset" engine that *parses leniently* will produce subtly wrong prompts for newer model families, and output quality regressions are the hardest class of bug to attribute — users will blame the engine. The subset must be *validated fail-closed* at registration, never approximated at run time.

- **EE:** Worst-case support story: "the model became stupid after update" with no error anywhere and no repro artifact. Demands that a template that fails the subset check is a *registration* failure with a named code, and that the effective template digest appears in diagnostics and certification profiles so quality escalations can be diffed instantly.
- **PM:** Partially disagree on strictness: if the first certified model set needs a construct we don't support, fail-closed means we ship nothing. Counterpoint accepted into scope: the certified model set is pinned by us (§13 profile), so the template matrix is *ours* to complete before release; third-party models outside the matrix can honestly report "template not supported" before load. That is a better UX than wrong answers.
- **Adjudication:** Validity confirmed; the strictness debate resolves to the same mechanism — the only safe behavior is reject-before-execute (spirit of RT-QI-001/003 and fail-closed policy §1). Accepted with the PM's clarification that unsupported templates produce an explicit not-supported state, which is a *product* outcome, not a defect.
- **Disposition:** ACCEPT. v0.0.2 §7.3: subset is a versioned spec; registration-time parse + capability check; unsupported → registration fails with `OKK-TPL-*`; chat-template support matrix shipped as data and surfaced in UI/CLI; `chat_template_digest` in plans and certification records.

### TF-03 — Auto-restart can mask degrading hardware (S2)

> **TF:** With a naive supervisor restart policy, a GPU entering a hardware-degrading state (Xid-class events, ECC errors) will be restarted forever: VRAM keeps getting corrupted, requests keep failing, and the customer never learns the card is dying. The engine must classify backend failures as `soft` vs `hardware`, enter a quarantined `DEGRADED` state, and stop automatic restarts after a bounded budget. This is also the concrete mechanism behind RT-COMP-008's "degraded distinct from not-ready."

- **EE:** Fully agrees and sharpens it: after the budget is exhausted, management (`admin/v1/engine/reset`, audited + confirm) must be the *only* recovery path, and the runbook link must be in the state payload. Also wants quarantine events as metrics counters for fleet monitoring.
- **PM:** Concern: a user who left a long job running overnight will see it stop instead of limp along. Mitigation accepted because "limping along" for LLM output means **silently wrong output**, which is exactly the product's #1 prohibition (RT-QI-001 class). Quarantine with an explanation is the trustworthy choice.
- **Adjudication:** Valid. Accepted; ties directly to RT-COMP-006/007/008.
- **Disposition:** ACCEPT. v0.0.2 §2.4/§10.1/§10.2: error class taxonomy, restart budget with backoff, quarantine state, audited manual reset, counters + event codes.

### TF-04 — Web console must remain a pure API client (S3)

> **TF:** The design says "pure API client," but nothing *verifies* it. History shows thin-client UIs accreting validation/business rules that then diverge from CLI. Make parity a tested, normative constraint, not a wish.

- **EE:** A UI that validates differently from the CLI produces tickets that don't reproduce from CLI steps. Wants the parity matrix executed against the *released* binaries, not just unit-tested modules.
- **PM:** Agrees; parity of the certified feature set is literally RT-ADMGT-001. Notes this also protects future integrations (Terraform-style automation clients) — the API is the product, the UI is one skin.
- **Adjudication:** Valid as a verifiability gap. Accepted.
- **Disposition:** ACCEPT. v0.0.2 §D3/§14.2: no-business-logic constraint restated as normative; CLI↔API↔UI parity matrix run in CI against built binaries.

### TF-05 — Move tokenizer + template rendering to the control plane (S2, proposal)

> **TF:** The control plane must know token counts for admission estimates and queue sizing; keeping tokenizer knowledge in two processes invites drift. Centralize tokenization in Rust, ship token IDs to the engine.

- **EE:** Opposes. Two tokenization implementations (even "one Rust copy + engine reuse via RPC") doubles the failure surface of the single hardest-to-debug class — prompt encoding. Support already lacks a way to reproduce a prompt exactly; an RPC hop makes it worse.
- **PM:** Neutral leaning oppose: no user-visible benefit; every latency budget is better spent on decode.
- **Adjudication:** Rejected on validity grounds: (a) admission token counting is a *planner input* the engine already owns alongside exact KV accounting (RT-SRV-002), and the control plane consumes the planner's result rather than recomputing it; (b) a Rust tokenizer copy would be a second implementation (drift risk TF himself flagged in TF-02); (c) the requirements place tokenizer + templates in the Runtime Core (§3.1), and per-request token-ID exchange would add a serialization hop on the hot path. If exact control-plane tokenization is ever needed (e.g., cost reporting), a token-count *query* against the engine is the right shape — recorded as a note, not adopted.
- **Disposition:** REJECT. No design change; note recorded in §6.2/§3.2 responsibilities (planner owns token estimation).

### EE-01 — Diagnostics must work when the engine is dead (S1)

> **EE:** OBS-005 requires bundles without a functioning inference worker, but v0.0.1's bundle content list is dominated by engine-derived data (routes, NVML snapshot, engine events). If the engine is crash-looping or quarantined — exactly when the user exports diagnostics — the bundle would be empty of everything interesting. The control plane must keep a last-known-good engine snapshot cache independently of engine liveness.

- **TF:** Agrees; also requires freshness stamps: a bundle mixing a 3-hour-old cached snapshot with live control-plane data must label each section's timestamp, or support will chase ghosts. Proposes the supervisor writes a compact snapshot on every heartbeat and on state transitions, so the worst-case staleness is bounded by the heartbeat interval.
- **PM:** This is the "it crashed before I could do anything" ticket class — highest priority for first-response quality. Wants the bundle manifest to state explicitly whether the engine was alive at export time.
- **Adjudication:** Valid; a requirement compliance gap (OBS-005) in the draft. Accepted.
- **Disposition:** ACCEPT. v0.0.2 §3.1 (`supervisor`, `diag`), §11.3, App. A (`Snapshot` RPC consumed by supervisor caching): cached engine snapshots with freshness timestamps + liveness watermark in bundle manifest.

### EE-02 — Restart storms flood support and mask state (S2)

> **EE:** Independent of hardware class, a deterministic engine bug (e.g., malformed manifest triggering a crash) will produce a supervisor restart storm: infinite process churn, log flooding, and the real error scrolls out of any bounded window. A restart budget + quarantine is needed as a general mechanism, not only for hardware faults.

- **TF:** Same mechanism as TF-03; merge the two into one policy with classification *input* (soft/hardware/deterministic-at-load). Additional requirement: after `k` restarts **while idle with no request activity**, escalate to quarantine even if errors look soft — an engine that cannot sit idle is not healthy.
- **PM:** Accepts; asks that the quarantine state render in the console with the count and the last error, since that is the first thing the user will see.
- **Adjudication:** Valid; largely co-designed with TF-03. Accepted.
- **Disposition:** ACCEPT (implemented jointly in v0.0.2 §10.2, incl. TF's idle-crash escalation and PM's quarantine rendering, cross-referenced §D3/PM-04).

### EE-03 — Display-reserve drift on Windows session events (S2)

> **EE:** The certified RTX 3090 is also the user's *display* GPU. VRAM held by the display stack changes on session lock/unlock, RDP attach/detach, and monitor topology change, after admission computed the plan. The design budgets a display reserve at plan time but never re-checks it. A user locking the screen mid-day should not trigger an OOM two hours later.

- **TF:** Partly agrees but warns against paranoid re-validation: reacting to every WTS event with full re-admission will cause false negatives (e.g., transient displays). Propose delta-checking measured display usage against the modeled reserve, with a threshold, and *degrade + block new loads* rather than aborting running requests.
- **PM:** Insists the user-visible outcome must be the degraded banner + remediation ("close the 4K HDR monitor / raise reserve"), because this class of failure otherwise reads as "okaki ate my VRAM."
- **Adjudication:** Valid concern, correctly scoped: the first-release requirement set only requires the reserve to be accounted at plan time (RT-MEM-003/004); continuous re-validation is an enhancement. Accepted as **P1** (design the event hook and degrade path in, ship the policy after certified-behavior testing).
- **Disposition:** PARTIAL (P1). v0.0.2 §10.1: session/topology-change event handling row — re-check display reserve, threshold → `DEGRADED`, new loads require fresh admission, running requests unaffected; reserve remains an operator-tunable (RT-MEM-005).

### EE-04 — Error codes need a knowledge-base convention (S3)

> **EE:** Stable codes exist, but escalation runs on a KB: every code must ship with a canonical user explanation, remediation steps, and a KB identifier, machine-readable, so docs, CLI `explain`, and diagnostic bundles all render the *same* text. Without one registry, three surfaces will drift and L1 will escalate what L2 already answered.

- **TF:** Agrees; additionally the registry must be append-only and versioned in-repo (`docs/errors.yaml`), with a CI check that every emitted code in source has a registry entry (no runtime string literals for codes).
- **PM:** Wants `okakictl explain <code>` as part of the CLI contract and the KB id rendered in the web console error toast.
- **Adjudication:** Valid. Accepted.
- **Disposition:** ACCEPT. v0.0.2 §5.1: single `docs/errors.yaml` registry (code, severity, component, explanation, remediation, KB id, protocol mapping), generated into docs/bundles; CI completeness check (see also §14.2).

### EE-05 — Audit log integrity (S3)

> **EE:** The audit store is append-only *by convention* (a writable SQLite file). For a system whose value proposition includes "no silent semantic change," auditors and escalation forensics need tamper evidence: a per-entry hash chain (seq + prev-hash) is cheap.

- **PM:** Cost is near zero at our request volumes; supports fully — the audit trail is a selling point vs. closed vendors.
- **TF:** Supports the chain, but flags that *retention/backup* of the chain must be addressed before claiming tamper evidence (a chain you can't verify independently of the writable DB is weak); proposes periodic published digests as the later strengthening step.
- **Adjudication:** Valid. The requirements text says only "append-oriented" (SEC-008), so this exceeds the letter; it directly protects RT-QI-008's evidence. Accepted as **P1**: hash chain in first release's schema (cheap, avoids migration), independent verification tooling/periodic digests deferred.
- **Disposition:** PARTIAL (P1). v0.0.2 §9 note records it; roadmap item.

### PM-01 — Gated-model credential and consent UX (S2)

> **PM:** Gated repositories (RT-MOD-010) are the dominant download path for the certified model class. The design mandates credentials "not written to logs" but doesn't define the *experience*: where does the user type the token, what happens in the web console (no TTY), and when is the license gate actually accepted? A confusing flow pushes users to paste tokens in URLs (leak risk).

- **TF:** Proposes a single rule: tokens enter only via interactive prompt or environment variable (`OKAKI_HF_TOKEN`); the management API accepts a *request-time* bearer for one acquisition only and never stores it; config file parsing rejects key names matching a credential pattern.
- **EE:** Add: bundle redaction must already cover the bearer header (it will, since redaction is allowlist-based per §9) and the CLI must never echo the token value in `import --dry-run` output. Wants an explicit negative test for "token pasted into config file → rejected."
- **Adjudication:** Valid (UX specification gap, not a security defect). Accepted.
- **Disposition:** ACCEPT (clarified). v0.0.2 §8/§12: credential intake rules, request-time-only API token, credential-key rejection in config parse, license-consent modal (UI) / explicit acknowledgment (CLI), covered by SEC-005/RT-MOD-010 tests.

### PM-02 — User-facing config presets (S2)

> **PM:** "Queue 128 / timeout 30 s / reserve 2 GiB" is fine for us but unapproachable for hobbyists. Offer named presets (e.g., `agile-7b`, `hybrid-large`) in the web console and CLI so first-run success doesn't require reading the memory model.

- **TF:** Condition: presets must expand to **explicit config values** at apply time; `config show` prints expanded values with source markers; no hidden magic at admission time. Otherwise we've created a second configuration system that support can't reproduce from a bundle.
- **EE:** Seconded TF's rule from the escalation side: a bundle must let me rebuild the exact admission inputs from files alone. Also wants presets versioned so a preset change doesn't silently re-qualify old plans (RT-ADM-007 handles invalidation if preset identity+revision enters the hardware/config snapshot digest — confirm).
- **Adjudication:** Valid product need; the engineering conditions resolve the risk. Accepted as "sugar over the same config" with the expansion rule and digest participation.
- **Disposition:** PARTIAL → implemented as ACCEPT-with-rules. v0.0.2 §12: presets are versioned data expanded to explicit values; expanded values (not preset names) participate in the admission snapshot digest; `config show` renders sources.

### PM-03 — Admission view must explain "why" (S3)

> **PM:** `NOT_RUNNABLE` with `limiting_resource=VRAM` satisfies RT-ADM-008 but still leaves the user guessing. The console (and CLI) must render the limiting resource, the largest feasible plan, and one actionable next step (e.g., "reduce slots to 2", "offload 12 more layers", KB link) with an apply shortcut where safe.

- **EE:** Also make the *rejected* plan part of the diagnostic bundle — "why couldn't my model load this morning" is a top-3 ticket.
- **TF:** Agrees, notes the planner already emits advisories (RT-ADM-008); this is purely a surfacing requirement. Confirm advisories are structured data, not prose, so all three surfaces render consistently.
- **Adjudication:** Valid (presentation-layer requirement; planner already emits the data). Accepted.
- **Disposition:** ACCEPT. v0.0.2 §D3 + §6.1: planner advisories are structured, versioned entries (`suggestion_kind`, changed-field, target value, KB id); UI/CLI render them; rejected plans retained in registry history and included in bundles.

### PM-04 — Certification/override status must be unmistakable (S2)

> **PM:** A run using a developer compatibility override (RT-COMP-005) or experimental non-loopback (SEC-003) must shout it: console banner, CLI status header, and watermark on every artifact, otherwise users will claim certification for uncertified runs and we'll be disputing bug reports about unsupported driver combos.

- **EE:** Strongly supports; wants the watermark on *inference response metadata* too where headers are permitted, so integrators can log it: `X-Okaki-Certification: certified | override | experimental`.
- **TF:** Acceptable; the watermark must come from the control plane's single compatibility decision object (already in §3.1 `compat`), never from each surface independently.
- **Adjudication:** Valid; largely implicit in v0.0.1 (§9, §11.3) but never stated as a UI/header requirement. Accepted.
- **Disposition:** ACCEPT. v0.0.2 §9/§11.3 + response header `X-Okaki-Certification` (§5.1) and console/CLI banner (§D3): `CERTIFIED | OVERRIDE(UNCERTIFIED) | EXPERIMENTAL(UNCERTIFIED)`, sourced from the single compat decision.

### PM-05 — Ship faster by forking llama.cpp / ggml (S2, proposal)

> **PM:** Time-to-market pressure is real. llama.cpp delivers GGUF inference, tokenizers, batching, and CUDA today. Forking it and layering our control plane on top would reach the certified performance bar far earlier than an independent runtime core. I'd trade purity for the RTX 3090 bar.

- **TF:** Rejects on architecture grounds: our requirements *prescribe* the separation of Runtime Core/Backend Adapters with vendor-free core semantics (ARC-004), a vendor-selection order (ARC-002), and an operation capability matrix with per-route provenance (RT-OP-*). A monolithic fork would make RT-OP-001..007 and the admission/planner contracts effectively unfalsifiable without heroic surgery; the fork then becomes the product, and our design becomes glue around someone else's roadmap.
- **EE:** Rejects on support grounds: every customer issue would need upstream triage; our error-code taxonomy, route reporting, and bounded-parsing hardening (SEC-006) would all be reimposed; and uncontrolled upstream merges are an audit nightmare for REL-*/OSS-* evidence.
- **PM (rebuttal):** Then how do we hit the first certification date? Propose mitigation: de-risk the two scariest modules (attention kernel, paged KV) with early prototypes on the certified hardware — accept that schedule risk is owned by the plan, not by the fork.
- **Adjudication:** Rejected — the proposal is directly barred by normative requirements, not merely by taste: REF-002 (no copying), REF-003 (design rests on this project's records), REF-004..006 (candidate status until verified), and the "independent specification policy" (§17.1) was adopted *deliberately* by the requirements review. The product intent (requirements §2.1 item 8: backend-independent core) makes a monolithic upstream fork an architectural anti-pattern for this project. Alternative accepted: GGUF/tokenizer/template **conformance vector suite** as the correctness oracle, plus PM's de-risking proposal (prototypes for attention + paged KV on certified hardware as the first engineering milestone).
- **Disposition:** REJECT (fork); alternative ACTIONS recorded — v0.0.2 §4.1 decision block, §14.2 conformance suite; prototype milestone to the project plan (out of design scope).

## Round 2 validity statistics

- ACCEPT: 10 (incl. 2 co-designed), PARTIAL: 3, REJECT: 2.
- Rejections were adjudicated against normative requirement text (REF-002/REF-003; §3.1 component boundaries), not preference; both rejected proposals have recorded rationale here per the change-control process (DOC-002).
- One requirements-side observation raised during discussion (no design change): requirements §13.2 gate `GPU_RAM_HYBRID ≥ 8 tok/s` should state the offloaded-layer ceiling used for certification to make the gate reproducible — forwarded to the requirements owner as a clarification request for v0.0.2 of the spec.

## Approval

- Principal Software Engineer: design v0.0.2 implements all ACCEPT/PARTIAL dispositions; REJECT dispositions documented above. Ready for re-review at next gate.
- Technical Fellow: pending verification of §5.3 handshake tests and §7.3 template fail-closed tests in CI.
- Escalation Engineer: pending KB seeding plan for `docs/errors.yaml` and the §10.2 quarantine runbook document.
- Product Manager: pending parity-matrix (TF-04) and admission-view advisory (PM-03) acceptance demos.
