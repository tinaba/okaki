# Release Certification — v0.1.0

> PR-091 (issue #103) — RC tag + certification checklist. Design:
> [`design.md`](design.md) §14.2, §17. Requirements:
> [`requirements.md`](requirements.md) §18 (REL-005), §19 (AC-018), §23
> (approval conditions). Plan: [`development-plan.md`](development-plan.md)
> §4, M14.
>
> This document is **record-only**: it does not affect code, builds, or CI
> gates. It maps every §23-style certification condition to the artifact
> that proves it and to that artifact's SHA-256 digest. All digest fields
> are `PENDING` in this scaffolding — no digest is estimated, and no
> condition is claimed until its digest is recorded.

## RC tag

| Field | Value |
|---|---|
| RC tag | `v0.1.0-rc.N` — `PENDING` (no RC tag cut) |
| Release tag | `v0.1.0` — `PENDING` (cut only after the RC gate below passes) |
| Gate | **No RC tag may be cut until every P0 condition has a non-`PENDING` digest in the table below.** |
| Owner | `tinaba` |
| Decision records | OKK-DEC-20261229-02 (PR-091 scaffolding) |

## Certification checklist

Priority: `P0` conditions block release approval; `P1` conditions are
recorded for completeness and do not block the RC tag. Digests are SHA-256
of the named artifact at the revision recorded in the manifest.

| # | Condition (requirements §23 / §18) | Priority | Artifact | Digest (SHA-256) | Status |
|---|---|---|---|---|---|
| 1 | Exact certification model, immutable revision, file digests, tokenizer/chat-template identities populated | P0 | Certified-model record (PR-083 profile) | `PENDING` | PENDING-RUNNER |
| 2 | Performance thresholds accepted or replaced through an approved decision record | P0 | Decision record (design §13.2) | `PENDING` | PENDING |
| 3 | Backend Operation Capability Matrix complete for the certified model graph | P0 | `schema/capability/` matrix data | `PENDING` | PENDING-RUNNER |
| 4 | All P0 requirements map to executable tests or auditable reviews | P0 | Verification matrix (requirements §20) + test evidence | `PENDING` | IN-PROGRESS |
| 5 | All P0 acceptance scenarios pass on the certified environment | P0 | Acceptance evidence bundle (AC-001..AC-015, AC-018) | `PENDING` | PENDING-RUNNER |
| 6 | Compatibility matrix complete | P0 | [`../schema/compatibility.yaml`](../schema/compatibility.yaml) | `PENDING` | PENDING-RUNNER (#107) |
| 6a | SBOM complete | P0 | `docs/sbom/rust.spdx.json` | `PENDING` | PASS (digest to be recorded) |
| 6b | Third-party notices complete | P0 | `docs/sbom/THIRD-PARTY-NOTICES.md` (PR-087) | `PENDING` | PASS (digest to be recorded) |
| 6c | Runtime Library Records complete | P0 | [`runtime-libraries.md`](runtime-libraries.md) | `PENDING` | PASS (digest to be recorded) |
| 7 | Release evidence has owner, reviewer, approval date, artifact digest, retention period | P0 | [`release-manifest.md`](release-manifest.md) | `PENDING` | IN-PROGRESS (owner set) |
| 8 | No P0 placeholder, unapproved waiver, or developer compatibility override remains | P0 | Certification walk-through (M14 exit criteria) | `PENDING` | PENDING-RUNNER |
| 9 | Every certification artifact identifies owner, reviewer, approval date, environment fingerprint, digest, retention, `superseded_by` (REL-001) | P0 | Release-manifest header | `PENDING` | PENDING-RUNNER |
| 10 | Release evidence includes requirement results, acceptance results, raw perf/endurance data, matrix revisions, SBOM, notices, known limitations (REL-002) | P0 | [`release-manifest.md`](release-manifest.md) | `PENDING` | IN-PROGRESS |
| 11 | Evidence immutable after approval; corrections supersede with a documented reason (REL-003) | P0 | Evidence registry | `PENDING` | PLANNED |
| 12 | Evidence retained at least 24 months or two supported minor release lines, whichever longer (REL-004) | P0 | Retention declaration | `PENDING` | PENDING |
| 13 | No certification claim while any P0 result missing, failed, waived without authority, or produced under developer compatibility override (REL-005) | P0 | This checklist (gate below) | `PENDING` | PENDING-RUNNER |
| 14 | Manifest binds source commit, build artifacts, model certification artifacts, test evidence, documentation revision by digest (REL-006) | P0 | [`release-manifest.md`](release-manifest.md) manifest digest | `PENDING` | PENDING |
| 15 | Portable Backend evaluation recorded without claiming certification (AC-016) | P1 | Phase 2 evaluation record | `PENDING` | PLANNED |
| 16 | Multi-GPU extension boundary demonstrated without public-semantics change (AC-017) | P1 | Phase 3 design + interface test | `PENDING` | PLANNED |
| 17 | Release and OSS evidence bound, no unresolved P0 placeholder (AC-018) | P0 | [`release-manifest.md`](release-manifest.md) | `PENDING` | IN-PROGRESS |

## Rules

- **No P0 placeholder.** A P0 condition whose digest field is still
  `PENDING` blocks the RC tag. `TBD`, missing hashes, and unspecified pass
  thresholds in a P0 certification record block release approval
  (DOC-004). A placeholder is never silently treated as a value.
- **No override in evidence.** No artifact may be produced under a
  developer compatibility override, and no P0 result may be waived without
  authority. Waivers and overrides invalidate certification (REL-005);
  evidence records the fact, never hides it.
- **No overwriting evidence.** Once approved, an artifact is immutable
  (REL-003). Corrections create a superseding artifact with a documented
  reason and set the prior artifact's `superseded_by`; the prior artifact
  is retained, never edited in place.
- **Digest discipline.** Every digest is SHA-256 over the artifact as
  recorded at its immutable revision. Digests are filled only from
  certified-runner evidence (PR-082 / PR-083 / PR-085, blocked on #104);
  no digest is estimated or copied from an uncertified host.
- **RC gate.** The RC tag `v0.1.0-rc.N` is cut only when all P0 rows
  above carry non-`PENDING` digests and conditions 8 and 13 hold. The
  release tag `v0.1.0` follows independent evidence walk-through by PSE
  and SA (M14 exit criteria).

## Change log

| Date | Change |
|---|---|
| 2026-12-29 | PR-091 scaffolding created (OKK-DEC-20261229-02). All digests `PENDING`; RC tag `PENDING`. |
