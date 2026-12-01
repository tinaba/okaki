# Runbook: bounded request queue full

**Codes covered:** `OKK-SRV-OVERLOADED`

## Symptom
`429` with `OKK-SRV-OVERLOADED` and a `retry_after_ms` / `Retry-After` value.

## Steps
1. Honor `Retry-After` — clients that retry immediately make it worse.
2. Check concurrency: `GET /metrics` queue depth vs the configured bound
   (default 128, adjustable in the documented safe range).
3. Long generations with many concurrent clients saturate the single engine;
   reduce concurrency or add capacity per the sizing notes in the ops docs.
4. If depth is low yet the queue still fills, check for a slow upstream on
   streaming requests (client disconnects are reaped; stuck ones fill slots).

## Escalation
Sustained overload with capacity to spare is a scheduler defect: capture
`/metrics` and file an issue.
