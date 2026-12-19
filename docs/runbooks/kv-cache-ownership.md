# Runbook: KV-cache ownership audit failure

**Codes covered:** `OKK-SRV-KV-OWNERSHIP`

## Symptom
The engine reports `OKK-SRV-KV-OWNERSHIP` (HTTP `500`): the paged KV-cache
block manager's release-time or shutdown ownership audit found a block whose
recorded owner disagrees with the slot holding it, or whose free state
contradicts the pool accounting. The manager latches shut immediately — no
further reservations or releases are attempted.

## Steps
1. Stop admitting new work: the cache state is no longer trustworthy, and
   continuing risks writing KV data across slot boundaries.
2. Drain or terminate the active model slot (`okakictl model unload` or the
   management API); a clean shutdown of the slot is expected even after the
   latch, since no further block ownership changes occur.
3. Let the supervisor restart the engine; the block manager is rebuilt from
   the admission plan on restart, so a restart always yields a clean pool.
4. Export a diagnostic bundle (`okakictl diagnostics export`) including the
   audit report (free/owned counts, slot count, first violating detail).

## Escalation
An ownership violation is an internal-consistency defect, not an operator
error. If it reproduces after a restart, file an issue with the diagnostic
bundle and the slot lifecycle trace; reference `RT-SRV-002` and design §10.3.