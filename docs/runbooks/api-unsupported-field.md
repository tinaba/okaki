# Runbook: unsupported inference field rejected

**Codes covered:** `OKK-API-UNSUPPORTED-FIELD`

## Symptom
A `/v1/chat/completions`, `/v1/responses`, or `/v1/messages` request fails
with a structured client error (`400`) carrying
`OKK-API-UNSUPPORTED-FIELD` naming the offending field. The request was
rejected before generation; nothing was sampled.

## Steps
1. Read the structured error detail to identify the field.
2. Check the profile documentation under `docs/api/` for that endpoint:
   - **Supported** — keep it, but check its documented bounds.
   - **Ignored** — accepted, but has no effect; remove it if you expected
     behaviour from it.
   - **Rejected** — remove it or emulate the behaviour client-side. Semantic-
     changing fields are never silently ignored (RT-API-005).
3. Re-issue the request without the rejected field.

## Escalation
A field documented as supported being rejected, or a rejected field being
accepted, is an adapter defect: capture the request and file an issue
referencing `RT-API-005`, design §5.1, and the affected profile document.
