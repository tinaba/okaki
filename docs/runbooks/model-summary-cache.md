# Runbook: registration summary cache rejection

**Codes covered:** `OKK-MDL-SUMMARY-INVALID`

## Symptom
The control plane logs `OKK-MDL-SUMMARY-INVALID` (HTTP `422`) when the
registration summary cache refuses an engine-reported model summary: a
required geometry field (`block_count`, `embedding_length`,
`vocabulary_size`, `context_length`) is zero, the architecture name is empty
or oversized, or the summary was presented for a model ID that is not
registered `READY`. No summary row is written — the cache never holds a
partial or unregistered entry.

## Why
The summary cache is the admission dry run's indexed input for immutable
model metadata (RT-ADM-002); NFR-P-007 bounds the admission dry run at 10 s
only when the model manifest and its summary are already indexed. A poisoned
or orphaned summary would silently feed wrong admission arithmetic, so the
cache fails closed on anything it cannot trust (design §3.1, §16 OD-7).

## Steps
1. Check which model ID the refusal names and confirm it is registered
   `READY` (`okakictl model list` or `GET /admin/v1/models`); an unregistered
   ID means the caller cached before (or without) registration.
2. Inspect the reported summary fields against the model's GGUF metadata;
   zeroed geometry usually means the engine parse did not complete or the
   reporting wiring sent a default-constructed summary.
3. Re-run the engine parse / acquisition reporting step, then retry the
   cache write. The write is idempotent for an identical summary.
4. If a *different* summary was already cached for the same model ID, the
   refusal is `OKK-MDL-REG-CONFLICT`, not this code: model metadata is
   immutable per registered model, so re-acquire under a new model ID rather
   than overwriting.

## Escalation
A summary that is valid at the source yet repeatedly refused indicates a
cache-schema or codegen drift. Export a diagnostic bundle, capture the
refusal detail line, and file an issue referencing `RT-ADM-002`,
`NFR-P-007`, and design §16 OD-7.