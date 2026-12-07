# GGUF model rejected on import

## Codes covered

`OKK-MDL-GGUF-NOT-GGUF`, `OKK-MDL-GGUF-MALFORMED`, `OKK-MDL-GGUF-TOO-LARGE`

## Symptom

A model import returns HTTP 422 with one of:

| Code | Meaning |
|---|---|
| `OKK-MDL-GGUF-NOT-GGUF` | The file is not a GGUF okaki can read: the magic is wrong, or the declared format version is not one okaki parses. |
| `OKK-MDL-GGUF-MALFORMED` | The GGUF is structurally inconsistent — a record ends mid-field, a tensor name or shape or type is out of range, two tensors share a name, or a tensor offset is not aligned. |
| `OKK-MDL-GGUF-TOO-LARGE` | The file declares tensor counts, offsets, or sizes beyond the ceiling okaki will allocate or address for. |

No model instance is created, and nothing already loaded is disturbed: the
rejection happens during the bounded header and tensor-table read, before any
tensor data is touched (design §8 step 4).

## Why this gate exists

A model file is untrusted input (SEC-006). okaki parses it with pre-declared
allocation ceilings so a crafted or damaged file cannot turn an import into an
unbounded allocation or an out-of-bounds read. The three codes separate the
operator's two real questions — "is this the right file?" from "is this file
too big for this machine?" — because the fixes differ: one is a download
problem, the other is a capacity decision.

The engine never degrades a bound silently. There is no flag that accepts a
malformed GGUF, and none should be added: the fail-closed behaviour is the
control (design §12).

## Procedure

1. Confirm what was actually offered for import:

   ```sh
   okakictl models list
   curl -s https://127.0.0.1:8443/admin/v1/models | jq .
   ```

   Note the path, the reported size, and the digest recorded in the audit log.

2. For `OKK-MDL-GGUF-NOT-GGUF`, check the header before blaming the tool:

   ```sh
   # First four bytes must be "GGUF".
   head -c 4 <path-to-file> | xxd
   ```

   A truncated download, an HTML error page saved under a `.gguf` name, or a
   different container format (safetensors, GGML v1) all produce this code.
   Re-acquire the file from the publisher and compare its digest with the
   published one.

3. For `OKK-MDL-GGUF-MALFORMED`, the file is damaged or hostile. Do not try to
   repair it and do not re-import a copy of the same bytes:

   ```sh
   # Re-acquire, then verify the digest matches the publisher's.
   okakictl models add --path <path-to-file>
   ```

   If a freshly downloaded, digest-matched file still reports this code, the
   parser and the file disagree about the format. Capture a diagnostic bundle
   and escalate — do not widen the parser to accept it.

4. For `OKK-MDL-GGUF-TOO-LARGE`, compare the declared shape against the
   certified target (one RTX 3090, 24 GiB):

   ```sh
   okakictl models list --verbose
   ```

   Use a smaller quantisation of the same model. Raising an okaki ceiling is a
   documented capacity change, not an operator workaround, and must go through
   an issue and a design note.

5. Re-import only after the cause is resolved. Every rejected import is
   written to the audit log with the code, the file path, and the digest, so
   the rejection is auditable after the fact.

## Escalation

Escalate to the engine owner with a diagnostic bundle when:

- a digest-verified file from the publisher is rejected as malformed (a parser
  defect is the likely cause and is a blocking bug against RT-MOD-*);
- a legitimate model is rejected as too large and no smaller quantisation
  exists for it (a capacity decision, not an operational one);
- the same import alternates between accepted and rejected, which would mean
  the parse is not deterministic.

Do not resolve any of these by relaxing a bound at runtime.