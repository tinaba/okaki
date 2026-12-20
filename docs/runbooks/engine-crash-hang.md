# Runbook: engine crash or heartbeat hang

**Codes covered:** `OKK-ENG-CRASH`, `OKK-ENG-HANG`,
`OKK-ENG-MODEL-CALL-FAILED`

## Symptom
`OKK-ENG-CRASH` (unexpected exit; supervisor restart policy applied) or
`OKK-ENG-HANG` (heartbeat deadline missed; engine treated as unresponsive —
design §2.4). Inference requests fail or stall; health shows `degraded`.
`OKK-ENG-MODEL-CALL-FAILED` is the model-lifecycle variant of the same
underlying cause: a `Load`/`Unload` issued while the engine is quarantined,
restarting, or erroring is refused or times out — check engine health first
(`okakictl status`) before retrying the management call.

## Steps
1. The supervisor restarts the engine automatically — first wait one restart
   cycle and retry.
2. `okakictl engine events` — locate the event before the crash; note the
   model revision and request shape involved.
3. On `OKK-ENG-HANG`, check GPU state and queue pressure; a thermal-derived
   stall surfaces as degraded first (DOC-004 §6).
4. Reproduce with the smallest workload that triggers it.

## Escalation
Export a diagnostic bundle immediately — it captures the CrashReport evidence
set (exit status, stderr tail, journal evidence, thermal snapshot at crash,
binary hash — requirements Appendix B.2) and works with a dead engine. File
an issue with the bundle and the reproduction.
