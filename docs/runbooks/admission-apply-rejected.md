# Admission apply rejected (OKK-ADM-0005, OKK-ADM-0006)

## Symptom

`POST /admin/v1/admission/apply` returns HTTP 409 with code `OKK-ADM-0005`
(revalidation failure) or `OKK-ADM-0006` (plan digest mismatch). The apply
was rejected; no model load is permitted against the stale plan, and the
currently applied admission (if any) is only cleared when the rejected
apply was a revalidation of the plan that is currently applied.

## Why this gate exists

Design §6.2 fixes the apply-time contract: a recorded plan is only applied
when revalidation from the currently observed inputs reproduces the
recorded `plan_digest`, the re-evaluated plan is still runnable, and the
placement is unchanged. Hardware changes, driver or capability-matrix
updates, a different model revision, or a changed slot / context / KV
format / backend route all invalidate the plan — fail-closed with an
explicit code instead of loading against numbers that no longer hold
(RT-ADM-004..007).

## Procedure

1. Read the `message` field: `OKK-ADM-0006` names the digest mismatch (the
   observed inputs hash to a different `plan_digest`); `OKK-ADM-0005`
   names the revalidation failure (no longer runnable, or a placement /
   offload-count change under an otherwise identical digest).

2. Compare the apply request against the recorded plan:

   ```sh
   curl -s https://127.0.0.1:8443/admin/v1/admission/plans/{plan_id} | jq .
   ```

   Likely causes: driver or capability-matrix revision moved, the model
   revision was re-resolved, free memory shrank below the plan budget, or
   `slots` / `context_limit_tokens` / `kv_format` differ from the dry-run.

3. Re-run the dry-run with the current observed inputs and apply the fresh
   plan:

   ```sh
   curl -s -X POST https://127.0.0.1:8443/admin/v1/admission/dry-run \
     -H 'content-type: application/json' -d @dry-run-request.json | jq .
   curl -s -X POST https://127.0.0.1:8443/admin/v1/admission/apply \
     -H 'content-type: application/json' \
     -d '{"plan_id":"<fresh plan_id>","request":<dry-run-request>}' | jq .
   ```

   Never force-apply a stale plan: there is no override flag by design.

## Escalation

If identical inputs still produce a digest mismatch or placement change,
capture both request bodies and the plan record, and check that
`crates/plan-digest` and `crates/admission-planner` agree with design
§6.2 / docs/canonical-json.md §3 before suspecting the environment.