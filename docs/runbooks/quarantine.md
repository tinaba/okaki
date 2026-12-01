# Runbook: model revision quarantined

**Codes covered:** (operational state — see `QuarantineRecord`, design §7.2.6)

## Symptom
A model revision stops being loadable and shows state `quarantined`
(`okakictl models list` / admin API).

## Why
okaki quarantines a revision after repeated engine crashes attributed to it
(see the crash/hang runbook) so one bad revision cannot take down the GPU
repeatedly. Quarantine is reversible.

## Steps
1. `okakictl models quarantine list` — shows the revision, reason, and crash
   window.
2. Confirm the revision's manifest and checksum: `okakictl models verify
   <name@revision>`.
3. If verification fails, delete and re-acquire the revision.
4. If verification passes and you have a fix or new engine build, clear the
   quarantine explicitly: `okakictl models quarantine clear <name@revision>`.

## Escalation
If the revision crashes the engine again after clearing, leave it quarantined
and file an issue with the diagnostic bundles from both episodes.
