# Admission plan history storage (OKK-ADM-0003, OKK-ADM-0004)

## Symptom

- `POST /admin/v1/admission/dry-run` returns HTTP 500 with code
  `OKK-ADM-0003`: a plan was produced but could not be written to the
  control-plane plan history, so the response was withheld instead of
  returning an unrecorded plan.
- `GET /admin/v1/admission/plans/{plan_id}` returns HTTP 404 with code
  `OKK-ADM-0004`: no recorded plan carries that `plan_id`.

## Codes covered

| Code | Meaning |
|---|---|
| `OKK-ADM-0003` | plan-history persistence failure (dry-run withheld, fail-closed) |
| `OKK-ADM-0004` | unknown `plan_id` in the plan history |

## Why this gate exists

Advisories and plans must be auditable (design §6.1/§6.2, PM-03): rejected
plans are retained in the plan history, and the structured advisories are
persisted per field so the CLI and API render them identically. A plan that
cannot be recorded is therefore not returned — returning it would create a
plan with no audit trail (fail-closed).

## Procedure

### OKK-ADM-0003 (persistence failure)

1. Check the control-plane state directory (default `%LOCALAPPDATA%\Okaki`
   on Windows): disk space, and write permissions for `plan-history.db`.

   ```powershell
   Get-ChildItem $env:LOCALAPPDATA\Okaki
   ```

2. If the database is corrupt, stop `okakid`, move `plan-history.db` aside
   (a fresh history is created on restart; prior plans are not rebuilt), and
   restart the service.

3. Retry the dry-run request. Dry-run has no admission, registry, or engine
   side effects, so retrying is always safe.

### OKK-ADM-0004 (unknown plan_id)

The plan history is bounded: each recorded plan prunes the oldest plans
beyond the retention cap (1024), so a `plan_id` can disappear while the
daemon keeps running. A missing id is not itself a fault — re-run the
dry-run if the plan is still needed.

1. List recorded plans and confirm the id:

   ```sh
   curl -s https://127.0.0.1:8443/admin/v1/admission/plans | jq '.[].plan_id'
   ```

2. Plans produced before plan history existed (or by an `okakid` running
   against a different state directory) are not present; re-run the dry-run
   to record a fresh plan.

## Escalation

If `plan-history.db` keeps failing writes on a healthy disk, capture the
`okakid` log lines around the failure and file an issue with the SQLite
error text and the state-directory layout.