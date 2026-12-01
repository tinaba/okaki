# Engine reset requires confirmation (OKK-ADM-0001)

## Symptom

`POST /admin/v1/engine/reset` returns HTTP 400 with code `OKK-ADM-0001`.
The reset is a deliberate operator action, so it is rejected unless the
request body carries an explicit confirmation.

## Why this gate exists

A quarantined engine has exhausted its restart budget in the rolling window
(design §10.2). Restarting it without understanding the crash pattern can
loop a failing GPU stack forever. The confirmation forces the operator to
look at the current status first.

## Procedure

1. Read the current state:

   ```sh
   curl -s https://127.0.0.1:8443/admin/v1/status | jq .
   ```

   Check `engine.quarantine_reason`, `engine.last_crash`, and any
   `docs/runbooks/quarantine.md` guidance for the crash kind.

2. Once the cause is understood (or the crash was external, e.g. a power
   event), send the confirmed reset:

   ```sh
   curl -s -X POST https://127.0.0.1:8443/admin/v1/engine/reset \
     -H 'content-type: application/json' \
     -d '{"confirm": true}'
   ```

3. Watch `/admin/v1/status` until `engine.phase` reaches `running`. The
   reset clears both the quarantine flag and the rolling restart ledger;
   a new crash starts a fresh budget.

Every reset — rejected or accepted — is written to the audit log.

## Escalation

If the engine quarantines again within one budget window after a confirmed
reset, do not reset again; collect a diagnostic bundle and file an issue
with the audit entries (design §10.5).
