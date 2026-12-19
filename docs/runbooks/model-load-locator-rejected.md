# Model load rejected: locator absent or digest mismatch

## Codes covered

`OKK-MDL-LOCATOR-ABSENT`, `OKK-MDL-DIGEST-MISMATCH`

## Symptom

A model load against the engine's lifecycle surface fails before the plan is
bound, with HTTP 400 or 409 and one of:

| Code | Meaning |
|---|---|
| `OKK-MDL-LOCATOR-ABSENT` | The `LoadRequest` did not carry the OD-12 locator triplet: `model_registry_id` or `model_file_path` is empty, or `model_digest_sha256` is not exactly 64 lowercase-hex characters. |
| `OKK-MDL-DIGEST-MISMATCH` | The locator file's SHA-256 differs from the digest on the request, or the file cannot be read at all (missing, empty, or no permission). |

The generation slot stays unbound and any previously loaded plan is untouched:
verification runs before the bind and before any mapping (design §16 OD-12).

## Why this gate exists

OD-12 (design §16, option A) makes model identity a verified locator, not a
path the engine trusts: the control plane resolves the admitted registry entry
into the absolute file path plus its SHA-256 digest and passes all three on the
same `Load` call, and the engine re-hashes the file before it maps anything.
This closes the window where a file swapped under a registered path would load
under the identity of the model it replaced (RT-COMP-007, RT-MEM-001).

The two codes separate "the caller dropped the locator" from "the file on disk
is not the file the registry describes". A missing locator is a caller defect;
a digest mismatch means the bytes changed after verification. Neither has a
runtime bypass, and none should be added: the fail-closed behaviour is the
control.

## Procedure

1. Confirm which code the engine returned and what was sent. The control plane
   logs the load attempt in the audit log with the registry ID and digest; the
   engine's gRPC status carries the code name.

   ```sh
   okakictl models list --verbose
   curl -s https://127.0.0.1:8443/admin/v1/models | jq .
   ```

2. For `OKK-MDL-LOCATOR-ABSENT`, the request was malformed — usually because
   it was hand-crafted or a client dropped a field. Re-issue the load through
   the control plane so the locator is populated from the applied admission
   plan. Never patch the engine to accept a partial locator.

3. For `OKK-MDL-DIGEST-MISMATCH`, first rule out "no file":

   ```sh
   # The locator path must exist, be non-empty, and be readable by okaki-engine.
   ls -l <model_file_path>
   ```

   If the file exists, compare its digest with the registry entry:

   ```sh
   # Windows: CertUtil -hashfile <path> SHA256
   sha256sum <model_file_path>
   ```

4. If the digest differs from the registry entry, the file changed after it
   was verified — a partial re-download, a copy from another machine, or a
   deliberate swap. Discard the file and re-run the acquisition's VERIFY step
   for the model so it is re-staged and re-verified from the source.

5. If the digest matches what the registry records but the load still fails,
   check whether the registry entry itself matches the publisher's published
   checksum. A wrong registry digest is a trust problem: re-verify the entry
   against the publisher before trusting the model again.

6. Retry the load only after the cause is resolved. Every rejection is written
   to the audit log with the code, the locator path, and both digests, so the
   sequence of load attempts is auditable after the fact.

## Escalation

Escalate to the engine owner with a diagnostic bundle when:

- a file whose digest matches the publisher's is rejected with
  `OKK-MDL-DIGEST-MISMATCH` (a hashing defect is likely and is a blocking bug
  against RT-COMP-007);
- the control plane populates the locator with an empty field (a control-plane
  defect — the population path must fail closed too);
- the same load alternates between accepted and rejected, which would mean the
  verification is not deterministic.

Do not resolve any of these by skipping verification or widening what counts
as a valid locator.