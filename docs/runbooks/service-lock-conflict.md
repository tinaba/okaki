# Runbook: second instance holds the service lock

**Codes covered:** `OKK-SVC-0102`

## Symptom
`okakid` fails at startup with `OKK-SVC-0102`.

## Steps
1. `okakictl status` — shows whether a healthy service is already running.
2. If the reported service is healthy, do not start a second one; use the CLI
   or API to interact with it.
3. If the lock is stale (service killed uncleanly), the service auto-recovers
   on the next start attempt after the lease expires; check the service
   supervisor state first.
4. On a single-user desktop, a leftover `okakictl` foreground run is the
   usual cause. Stop it.

## Escalation
If the conflict persists after all processes are stopped, include the lock
path and process list in the issue.
