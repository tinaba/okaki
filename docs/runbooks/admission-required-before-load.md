# Model load refused without applied admission (OKK-ADM-0007)

## Symptom

A model load request is refused with HTTP 409 and code `OKK-ADM-0007`:
no admission plan has been successfully applied for that model.

## Why this gate exists

RT-ADM-006 (design §6.2): the control plane never loads a model before
admission has succeeded. The applied admission recorded by
`POST /admin/v1/admission/apply` is the durable proof of that gate; the
load path consults it and fails closed when it is missing, was invalidated
by a later configuration change (RT-ADM-007), or belongs to a different
model.

## Procedure

1. Check the current gate state:

   ```sh
   curl -s https://127.0.0.1:8443/admin/v1/admission/applied | jq .
   ```

   HTTP 404 with `OKK-ADM-0004` means no admission is applied at all.

2. Dry-run and apply an admission plan for the requested model
   (see `admission-apply-rejected.md` for rejection handling):

   ```sh
   curl -s -X POST https://127.0.0.1:8443/admin/v1/admission/dry-run \
     -H 'content-type: application/json' -d @dry-run-request.json | jq .
   curl -s -X POST https://127.0.0.1:8443/admin/v1/admission/apply \
     -H 'content-type: application/json' \
     -d '{"plan_id":"<plan_id>","request":<dry-run-request>}' | jq .
   ```

3. Retry the load. The applied admission covers exactly one model at a
   time (single active model instance); applying a plan for another model
   invalidates the previous admission.

## Escalation

If an applied admission exists for the right model but the load still
reports `OKK-ADM-0007`, capture the load request, `GET
/admin/v1/admission/applied`, and the plan record, and file an issue —
the gate must never be bypassed from the load path.