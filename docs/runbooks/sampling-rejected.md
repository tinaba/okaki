# Runbook: sampling parameters rejected

**Codes covered:** `OKK-SRV-SAMPLE-INVALID`

## Symptom
A generation request fails with a structured client error (`400`) carrying
`OKK-SRV-SAMPLE-INVALID`: the request carried sampling parameters outside the
documented ranges — temperature outside `[0, 2]`, `top_p` outside `(0, 1]`, or
a NaN/inf value. The engine refuses the request instead of clamping
(fail-closed; RT-API-005).

## Steps
1. Inspect the request payload (or client library configuration) for
   `temperature`, `top_p`, and `top_k`; identify the field that is out of
   range or non-finite.
2. Re-issue the request with in-range values. A `temperature` of `0` selects
   greedy decoding and is always valid.
3. If a client keeps sending malformed values, check for proxy or SDK layers
   that transform numeric fields (string coercion, `NaN` serialization from
   JSON parsers).
4. Repeated rejections from a single client with otherwise valid traffic do
   not indicate an engine defect; no engine restart is warranted.

## Escalation
A rejection where every documented field is verifiably in range is an engine
defect: capture the request payload, `/metrics`, and file an issue referencing
`RT-API-004/005` and design §7.3.