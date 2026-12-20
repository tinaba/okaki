# Model registration rejected (VERIFY + REGISTER)

## Codes covered

`OKK-MDL-REG-MANIFEST-INVALID`, `OKK-MDL-REG-FILE-ABSENT`,
`OKK-MDL-REG-DIGEST-MISMATCH`, `OKK-MDL-REG-CONFLICT`, `OKK-MDL-REG-IO`,
`OKK-MDL-REG-NOT-FOUND`, `OKK-MDL-REG-IN-USE`

## Symptom

The acquisition pipeline reaches VERIFY + REGISTER (design §8, steps 4–5) and
the model does **not** become READY. Registration is the only point where a
model becomes visible to inference, so a rejection here means the model never
leaves staging:

| Code | Meaning |
|---|---|
| `OKK-MDL-REG-MANIFEST-INVALID` | The Ready Manifest is incomplete or unsafe: a required RT-MOD-011 field is missing or empty, a model ID or file path could escape the models directory (absolute path, `..`, duplicate entry), or a digest is not a lowercase SHA-256. |
| `OKK-MDL-REG-FILE-ABSENT` | A file the manifest declares is missing from the staged directory, so the every-file SHA-256 check cannot run. |
| `OKK-MDL-REG-DIGEST-MISMATCH` | A staged file hashes to something other than its manifest entry — the content is not bit-identical to what the manifest attests. |
| `OKK-MDL-REG-CONFLICT` | The model ID is already registered READY with a different manifest digest. The registry is immutable. |
| `OKK-MDL-REG-IO` | The registry row insert or the atomic directory commit failed; the transaction rolled back and no partial registration exists. |
| `OKK-MDL-REG-NOT-FOUND` | A management operation named a model ID the registry does not hold as `READY`; only registry rows are operable. |
| `OKK-MDL-REG-IN-USE` | A delete was refused because the applied admission plan still references the model; the load-only-after-admission invariant would be left dangling. |

## Why this gate exists

Registration is a single atomic commit point (design §8 step 5): a SQLite
transaction inserts the Ready Manifest row and the staged directory is renamed
into the models directory only after every file has been re-hashed at its
committed location. AC-011 forbids partial exposure — a model is either fully
READY with a complete, verified manifest, or nothing changes. The five codes
separate the operator's real questions — "is the manifest itself wrong?", "is
content missing?", "is content corrupt?", "does this ID already exist?", or
"did storage fail?" — because the fixes differ.

There is no flag or admin path that registers unverified or partially
verified content; a bypass would defeat the digest chain from acquisition
through to inference.

## Procedure

1. Read the rejection. The audit log records the code, the model ID, and the
   manifest digest:

   ```sh
   okakictl admin audit --tail | grep OKK-MDL-REG
   ```

2. `OKK-MDL-REG-MANIFEST-INVALID` — the manifest is wrong before any hashing
   happens. Re-run the acquisition pipeline that produced it (resolution and
   precheck feed the manifest); do not hand-edit a Ready Manifest. If the
   rejection names a path, check the source repository layout — a file stored
   under a nested or absolute path in the manifest is treated as unsafe by
   design.

3. `OKK-MDL-REG-FILE-ABSENT` — the staged directory does not contain every
   declared file. Check whether an earlier pipeline stage failed silently or
   the staging directory was cleaned (see the age-limited staging cleanup):

   ```sh
   okakictl models staging list
   ```

   Re-stage the acquisition and retry. Never register from a partial file set.

4. `OKK-MDL-REG-DIGEST-MISMATCH` — staged content does not match the manifest.
   Discard the staged directory for that model and re-acquire from the source;
   a mismatch after verification usually means the source changed under a
   pinned revision or the copy was interrupted. Do not "update" the manifest
   to match the bytes — the manifest is the attestation, the bytes are the
   claim.

5. `OKK-MDL-REG-CONFLICT` — the ID already exists. This is the immutable
   registry doing its job. Inspect the registered manifest:

   ```sh
   okakictl models list --verbose
   ```

   If the running deployment needs different content, acquire it under a new
   model ID; retiring the existing registration is a deliberate operator
   decision, not a registration retry.

6. `OKK-MDL-REG-IO` — storage failed and the transaction rolled back. Check
   disk space and the registry database health, confirm the model does not
   appear in `okakictl models list` (it must not), and retry. If the failure
   repeats on a healthy disk, capture a diagnostic bundle.

7. `OKK-MDL-REG-NOT-FOUND` / `OKK-MDL-REG-IN-USE` on a management call — the
   model ID is simply not operable (never registered, or still referenced by
   the applied admission). List registrations (`okakictl models list`), check
   the applied admission (`okakictl admission applied`), unload or re-plan
   before deleting.

8. Every rejection is written to the audit log with the code, the model ID,
   and the manifest digest, so the operator's next action is auditable.

## Escalation

Escalate to the control-plane owner with a diagnostic bundle when:

- a manifest that validates by hand is rejected as invalid (validator defect);
- a re-acquired, digest-verified file still reports `OKK-MDL-REG-DIGEST-MISMATCH`
  (possible storage or copy corruption — blocking against RT-MOD-005);
- `OKK-MDL-REG-IO` repeats after confirming healthy disk and database state;
- a registered model disappears from the list without an operator action
  (would mean the atomic commit is not durable — critical against AC-011).

Do not resolve any of these by registering content directly into the models
directory or by relaxing the digest checks.