# Dry-run admission rejected (OKK-ADM-0002)

## Symptom

`POST /admin/v1/admission/dry-run` returns HTTP 422 with code
`OKK-ADM-0002`. The request was rejected before any plan was produced;
dry-run never mutates state, so nothing needs to be rolled back.

## Why this gate exists

The admission planner is fail-closed (design §6.2): a request with missing
budget inputs, a non-positive or out-of-range value, an unknown runtime
profile, or a `MANUAL` placement without an in-range GPU layer count is
rejected with an explicit reason instead of being silently adjusted or
planned against guessed numbers.

## Procedure

1. Read the `message` field of the error response; it names the offending
   field and the reason (e.g. `slots must be at least 1`,
   `runtime_profile`, `manual_gpu_layers`).

2. Correct the request body. Common causes:
   - budget inputs not yet resolvable (model not fully ingested, engine
     snapshot unavailable) — re-check `/admin/v1/status` and the model
     registry first;
   - `runtime_profile: "MANUAL"` without `manual_gpu_layers`, or with a
     value outside `0..total_layers`;
   - unknown fields in the JSON body (the endpoint rejects typos rather
     than ignoring them).

3. Re-send the request:

   ```sh
   curl -s -X POST https://127.0.0.1:8443/admin/v1/admission/dry-run \
     -H 'content-type: application/json' \
     -d @dry-run-request.json | jq .
   ```

   A rejected dry-run is not an audit event by itself; the successful plan
   responses and any later apply carry the audit trail.

## Escalation

If the request looks complete but is still rejected, capture the exact
request body and the error `message`, and check that the planner constants
in `crates/admission-planner/src/budget.rs` have not diverged from design
§6.1. File an issue with the reproduction if the mismatch is confirmed.