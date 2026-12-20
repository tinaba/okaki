# Runbook: grammar / JSON-Schema constraint rejected

**Codes covered:** `OKK-SRV-CONSTRAINT-REJECTED`

## Symptom
A generation request fails with a structured client error (`400`) carrying
`OKK-SRV-CONSTRAINT-REJECTED`: the grammar or JSON-Schema constraint could not
be enforced and was rejected before the first token. This is the
enforce-or-reject path (RT-API-008): the engine never falls back to
unconstrained decoding.

## Steps
1. Read the structured error detail to identify the schema problem. The most
   common causes are outside the documented bounded subset:
   - keywords the subset does not implement (`$ref`, `oneOf`, `anyOf`,
     `patternProperties`, numeric `additionalProperties`, tuple `items`);
   - a schema exceeding the documented bounds (64 KiB, depth 8, 64 nodes,
     16 properties per object);
   - `\u` escapes in string literals.
2. Simplify the schema to the supported subset (`type`, `properties`,
   `required`, boolean `additionalProperties`, single-schema `items`) or
   remove the constraint and validate output client-side.
3. Re-issue the request. Compilation happens before the first token, so a
   rejection consumes no GPU time and cannot leak partial output.

## Escalation
A rejection of a schema inside the documented subset is an engine defect:
capture the schema, the error detail, and file an issue referencing
`RT-API-008`, design §7.3, and the OD-2 ruling (design §16).