# Runbook: model acquisition PRECHECK rejected

Codes covered: `OKK-MDL-CAPACITY-INSUFFICIENT`, `OKK-MDL-FORMAT-UNSUPPORTED`,
`OKK-MDL-LICENSE-UNDECLARED`, `OKK-MDL-GATE-ACCEPTANCE-REQUIRED`.

## Symptom

A model acquisition (`okakid` model management surface, M8 pipeline RESOLVE →
PRECHECK → STAGING → VERIFY → REGISTER) stops with one or more of the codes
above and no bytes are downloaded. The acquisition is `FAILED (REMOVABLE)`:
nothing was staged, so there is nothing to clean up and no partial download to
resume (design §8).

## Why this gate exists

PRECHECK is step 2 of the acquisition pipeline (design §8, RT-MOD-002, PM-01).
It evaluates *declared metadata only* — publisher-declared size, format,
license, and gated status — against local policy before any download starts,
so an operator never burns bandwidth or disk on a model okaki could never
serve. Fail-closed: a gate that cannot be evaluated is a rejection, and the
report lists every gate that failed at once. Gated models additionally require
an explicit operator acceptance recorded in the audit log; an acceptance is
bound to one exact source reference and never transfers to another model.

## Procedure

1. Read the precheck report in the acquisition response (or the audit entry
   `models.precheck`): findings list the stable code per failed gate.
2. `OKK-MDL-CAPACITY-INSUFFICIENT` — the declared expected size does not fit
   free capacity (or no positive size was declared). Free space on the model
   store volume (remove old model bundles / staging debris after age-limited
   cleanup runs) or choose a smaller model, then retry the acquisition.
3. `OKK-MDL-FORMAT-UNSUPPORTED` — the declared container format is not GGUF.
   Okaki's first certified target loads GGUF only; structural GGUF validation
   happens later in VERIFY. Choose a repository that publishes GGUF weights.
4. `OKK-MDL-LICENSE-UNDECLARED` — the repository declares no license
   metadata. Okaki does not acquire models of unknown license; choose a
   repository that declares one (the declared value is kept in the
   acquisition manifest).
5. `OKK-MDL-GATE-ACCEPTANCE-REQUIRED` — the repository is gated and no
   operator acceptance exists for that exact source reference. Complete the
   audited acknowledgment flow (console modal / CLI: `okakictl`), which
   records the acceptance in the audit log, then retry. Accepting terms for a
   different model never unlocks this one. Credentials for gated fetches are
   provided interactively or via environment at request time only and are
   never stored (RT-MOD-010, SEC-005) — a credential problem is not a
   precheck problem; see the credential runbooks if auth fails later.
6. Retry the acquisition after remediation. PRECHECK is deterministic: the
   same declared metadata gives the same report, so retrying without changing
   anything will fail identically.

## Escalation

If PRECHECK rejects metadata you can verify is correct (for example a GGUF
repository whose declared format okaki does not recognize), the acquisition
metadata parsing in RESOLVE may be dropping or misreading fields — capture the
acquisition request payload and the audit entries
(`models.precheck`, `models.accept_gate`) and file an `area:model` issue with
the source reference (without credentials) and both findings.