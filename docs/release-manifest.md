# Release Manifest — v0.1.0

> PR-090 (issue #102) — release evidence bundle scaffolding. Design:
> [`design.md`](design.md) §14.2, §17. Requirements:
> [`requirements.md`](requirements.md) §18 (REL-001..006), §19 (AC-018).
> Plan: [`development-plan.md`](development-plan.md) §4, M14.
>
> This document is **record-only**: it does not affect code, builds, or CI
> gates. It is the structural skeleton of the v0.1.0 release evidence
> bundle. Measured values, digests, and approval dates are filled in only
> from certified-runner evidence (PR-082 / PR-083 / PR-085, blocked on
> #104); **no value in this file is estimated or guessed**. Every unfilled
> field carries an explicit `PENDING` / `PENDING-RUNNER` marker.

## Header

| Field | Value |
|---|---|
| Version | `v0.1.0` |
| Release tag | `PENDING` (no tag cut; the RC tag is declared in [`release-certification.md`](release-certification.md)) |
| Manifest digest | `PENDING` (SHA-256 of this file, computed at release freeze; REL-006) |
| Source commit | `PENDING` (head of `main` at release freeze) |
| Certification runner | `PENDING-RUNNER` (#104 — certified RTX 3090 Windows runner, A-3 / R-2) |
| Environment fingerprint | `PENDING-RUNNER` (REL-001; recorded by the runner, PR-082) |
| Owner | `tinaba` |
| Reviewer | `PENDING` |
| Approval date | `PENDING` |
| Evidence retention | `PENDING` (REL-004 floor: at least 24 months or two supported minor release lines, whichever is longer) |
| Decision records | OKK-DEC-20261229-01 (PR-090 scaffolding), OKK-DEC-20261229-02 (PR-091 scaffolding) |

## Requirement results

Status legend (evidence only; no status is asserted without a PR, issue, or
merged milestone behind it):

- `PASS` — evidence exists on `main` (merged PR / completed milestone).
- `IN-PROGRESS` — under construction in the current milestone (M13/M14).
- `PENDING-RUNNER` — measurement on the certified runner required
  (PR-082 / PR-083 / PR-085; blocked on #104).
- `PLANNED` — milestone not yet started; no claim made.
- `PENDING` — record not yet written.

Families are listed in `docs/requirements.md` section order. ID ranges are
the complete set of 185 requirement IDs in the specification.

| Requirement IDs | § | Status | Evidence / next step |
|---|---|---|---|
| DOC-001..DOC-005 | §1 | PASS | Documentation governance; PR-089 runbook/link gate, PR-087 SBOM/notices. DOC-004 placeholder rule enforced by `scripts/validate_requirements.py` |
| ARC-001..ARC-006 | §2 | PASS | Architecture verified through M0–M12 (M3 ingest, M4–M11 runtime, M12 observability; PR #224) |
| RT-BE-001..RT-BE-010 | §3 | PASS | Engine bootstrap + NVML/CUDA validation (M2); kernels delivered in M5 (complete through M12) |
| RT-OP-001..RT-OP-007 | §4 | PASS | Capability-matrix rows shipped as data; gate verified in M4/M5 (complete through M12) |
| RT-MEM-001..RT-MEM-008 | §5 | PASS | Budget model (M4) and runtime execution (M5/M6) delivered (complete through M12) |
| RT-ADM-001..RT-ADM-008 | §6 | PASS | Planner dry-run/apply delivered in M4 (complete through M12) |
| RT-QI-001..RT-QI-009 | §6 | PASS | Quality integrity delivered in M10/M11 (PR #223; complete through M12) |
| RT-SRV-001..RT-SRV-012 | §7 | PASS | Serving engine delivered in M6 (complete through M12) |
| RT-MOD-001..RT-MOD-012 | §8 | IN-PROGRESS | M3 ingest (loader, tokenizer, templates) and M8 acquisition pipeline delivered; M8 #201 (PR-062b interrupt matrix) still open |
| RT-API-001..RT-API-008 | §9 | PASS | API profiles + conformance delivered in M7 (PRs #213–#218; complete through M12) |
| RT-ADMGT-001..RT-ADMGT-005 | §9 | PASS | Admin surfaces delivered in M9 (complete through M12) |
| SEC-001..SEC-009 | §10 | IN-PROGRESS | Path hardening (M3) delivered; M8 full boundary tests still open |
| RT-COMP-001..RT-COMP-008 | §11 | PENDING-RUNNER | Compatibility gate built (M2); certified values only from #104 runner (#107) |
| OBS-001..OBS-006 | §12 | PASS | Observability delivered in M12 (PR #224: metrics, diagnostic bundle, audit query, perf harness) |
| NFR-P-001..NFR-P-009 | §13 | PENDING-RUNNER | Thresholds proposed in §13.2; measured runs in PR-083 (M13) |
| NFR-R-001..NFR-R-010 | §14 | PENDING-RUNNER | Endurance gates in PR-084 / PR-085 (M13) |
| RT-PORT-001..RT-PORT-007 | §15 | PLANNED | Portable-backend evaluation in Phase 2 (P1) |
| RT-MGPU-001..RT-MGPU-006 | §16 | PLANNED | Multi-GPU extension boundary in Phase 3 (P1/P2) |
| REF-001..REF-008 | §17 | PASS | Reference records audited (REF-008 conformance vectors); candidate status until verified |
| OSS-001..OSS-008 | §17 | PASS | PR-087 SBOM/notices, PR-088 Runtime Library Records, `cargo deny` hardening |
| REL-001 | §18 | PENDING-RUNNER | Artifact metadata schema defined; fingerprint/digest filled by runner evidence |
| REL-002 | §18 | IN-PROGRESS | This manifest is the bundle; raw perf/endurance sections are `PENDING-RUNNER` (PR-082/083/085 on #104, see below) |
| REL-003 | §18 | PLANNED | Immutability/supersession enforced at approval (M14 freeze) |
| REL-004 | §18 | PLANNED | Retention period declared at freeze (floor above) |
| REL-005 | §18 | PENDING-RUNNER | No certification claim until every P0 result is non-PENDING (see [`release-certification.md`](release-certification.md)) |
| REL-006 | §18 | PENDING | Manifest digest computed at release freeze |

### Approval conditions — requirements §23 (Version 0.0.1)

| # | Condition (requirements §23) | Status |
|---|---|---|
| 1 | Exact certification model, immutable revision, file digests, tokenizer/chat-template identities populated | PENDING-RUNNER |
| 2 | Proposed performance thresholds accepted or replaced through an approved decision record | PENDING |
| 3 | Backend Operation Capability Matrix complete for the certified model graph | PENDING-RUNNER |
| 4 | All P0 requirements map to executable tests or auditable reviews | IN-PROGRESS |
| 5 | All P0 acceptance scenarios pass on the certified environment | PENDING-RUNNER |
| 6 | Compatibility matrix, SBOM, third-party notices, Runtime Library Records complete | PENDING-RUNNER (SBOM, notices, and library records are PASS; matrix version fields pending, #107) |
| 7 | Release evidence has owner, reviewer, approval date, artifact digest, retention period | IN-PROGRESS (owner set; reviewer/date/digest/retention PENDING) |
| 8 | No P0 placeholder, unapproved waiver, or developer compatibility override remains | PENDING-RUNNER |

Milestone state (corrected 2026-12-30; `docs/development-plan.md` §2):
M0–M12 complete; M13 in progress (PR-086 AC-013 and PR-084 AC-014 suites
complete, PR-081 harness complete; PR-082/083/085 still `PENDING-RUNNER`
on #104); M14 in progress (PR-087/088/089 complete, PR-090/091 scaffolding
complete). No measured value, digest, approval date, or retention period
has been filled in by this correction — all remain `PENDING` /
`PENDING-RUNNER`.

## Acceptance results

| ID | Scenario | Status | Evidence / note |
|---|---|---|---|
| AC-001 | Certified startup | PENDING-RUNNER | Startup path built (M2); certified-profile pass requires #104 runner |
| AC-002 | Incompatible runtime | PENDING-RUNNER | Fail-closed gate built (M2); driver-spoof injection in PR-086 |
| AC-003 | Full-GPU admission and inference | PLANNED | Planner level in M4; runtime in M5 |
| AC-004 | GPU/RAM hybrid inference | PLANNED | Planner level in M4; runtime in M6 |
| AC-005 | CPU/RAM execution | PLANNED | M5/M6 |
| AC-006 | Admission rejection | PLANNED | M4 |
| AC-007 | Quality integrity | PLANNED | M11 |
| AC-008 | Operation coverage | PLANNED | M5 (routes reported by diagnostics) |
| AC-009 | API compatibility | PLANNED | M7 conformance suite |
| AC-010 | Queue overload and fairness | PLANNED | M6 |
| AC-011 | Atomic model registration | PLANNED | M8 |
| AC-012 | Loopback security boundary | IN-PROGRESS | Loopback-only binding from M1; full boundary tests in M3/M8 |
| AC-013 | Worker failure isolation | PENDING-RUNNER | Suite code implemented (PR-086 scope); final acceptance PENDING-RUNNER (OKK-DEC-20261227-01 Q1=C, conditional approval) |
| AC-014 | Lifecycle repetition (100 cycles) | PENDING-RUNNER | Suite code implemented (PR-084 scope); final acceptance PENDING-RUNNER (OKK-DEC-20261227-01 Q1=C, conditional approval) |
| AC-015 | Performance and endurance (8-hour soak) | PENDING | PR-085 soak not yet run; gates in M13 |
| AC-016 | Portable Backend evaluation | PLANNED | Phase 2 (P1); evaluation only, no certification claim |
| AC-017 | Multi-GPU extension boundary | PLANNED | Phase 3 (P1); design + interface test only |
| AC-018 | Release and OSS evidence | IN-PROGRESS | This manifest + [`release-certification.md`](release-certification.md); final pass requires no unresolved P0 placeholder |

## Raw perf/endurance data

`PENDING-RUNNER` — no measured values are recorded in this scaffolding.

The following are filled in, in place, from `perf/` harness output once the
certified runner (#104, PR-082) is integrated; nothing is estimated:

- Raw TTFT / decode-throughput runs (PR-083, design §13.2 thresholds) —
  `PENDING-RUNNER`
- 100-cycle load/unload VRAM/RAM slope data (PR-084) — `PENDING-RUNNER`
- 8-hour soak success-rate, degradation, queue-timeout records (PR-085) —
  `PENDING-RUNNER`
- Fault-injection results (PR-086) — `PENDING-RUNNER`

## Matrix revisions

| Matrix | Source of truth | Revision at scaffolding | Status |
|---|---|---|---|
| Compatibility matrix | [`../schema/compatibility.yaml`](../schema/compatibility.yaml) | `schema_version: "0.1"`, entry `rtx3090-win11` (candidate) | Version fields are `pending-certified-testing` (A-3); completion blocked by #104, tracked as #107 |
| Backend Operation Capability Matrix | `schema/capability/` | Shipped as data files (RT-OP-001..005); rows versioned | Complete only after certified-model graph enumeration (M5) |
| Error-code registry | [`../schema/errors.yaml`](../schema/errors.yaml) | Generated via `scripts/gen_errors.py` | Current on `main`; drift-checked in CI |

Matrix revisions are restated in every admission plan digest
(RT-ADM-004/005) and re-digested in this manifest at release freeze
(REL-006). No matrix field is filled by inference or copied from an
uncertified host (#107 scope).

## Known limitations

- Staging retention is fixed at 7 days and not configurable (DEC-05).
  Age-limited staging cleanup is audited (RT-MOD-009); the retention
  window itself is a pending configurability decision.
- HTTP client dependency is unlicensed for release purposes until the M6
  license review (DEC-04); release approval waits on that review.
- The compatibility matrix version fields (driver / CUDA / cuBLASLt /
  NVML) are `pending-certified-testing` until the #104 runner produces
  certified evidence (#107); the runtime fails closed meanwhile
  (RT-COMP-002).
- Certification profile is Windows 11 x64 + one NVIDIA RTX 3090 only
  (requirements §2.2); no other hardware is certified for v0.1.0.
- One active model instance, loopback-only exposure; multi-GPU,
  multi-instance, and non-NVIDIA backends are Phase 2/3 roadmap work.
- Performance thresholds in design §13.2 are a proposal, not yet accepted
  or replaced by an approved decision record (§23 condition 2).
- This manifest records structure only: measured values, digests,
  reviewer, approval date, and retention period are all `PENDING` /
  `PENDING-RUNNER` until PR-082 / PR-083 / PR-085 land.

## Owner / reviewer / retention

| Role | Value |
|---|---|
| Owner | `tinaba` |
| Reviewer | `PENDING` |
| Approval date | `PENDING` |
| Retention | `PENDING` — at least 24 months or two supported minor release lines, whichever is longer (REL-004) |
| Manifest digest | `PENDING` (SHA-256, at freeze; REL-006) |
| Superseded by | — (no superseding artifact yet) |

## Change log

| Date | Change |
|---|---|
| 2026-12-29 | PR-090 scaffolding created (OKK-DEC-20261229-01). Structure only; all measurements `PENDING-RUNNER`. |
| 2026-12-30 | Status correction only (OKK-DEC-20261230-02): milestone state M0–M12 complete, M13/M14 in progress; requirement-family statuses updated to merged evidence. No measurement, digest, approval date, or retention value changed. |
