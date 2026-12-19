# Model source reference rejected

## Codes covered

`OKK-MDL-SRCREF-INVALID`, `OKK-MDL-REVISION-UNRESOLVED`

## Symptom

A model acquisition request is refused with one of:

| Code | HTTP | Meaning |
|---|---|---|
| `OKK-MDL-SRCREF-INVALID` | 400 | The `source_ref` does not match the design §5.4 grammar: unknown scheme, `hf:` without its mandatory `@<revision>`, malformed repo or revision, non-`https://` url, or url without a canonical 64-hex `#<sha256>` fragment. |
| `OKK-MDL-REVISION-UNRESOLVED` | 409 | A mutable `hf` revision (branch or tag) could not be pinned to an immutable commit SHA: the revision does not exist, the repository is gated without an acceptable credential, or the resolver's answer was not a full commit SHA. |

Nothing is downloaded and no partial state is left behind: the reference is
validated and pinned before staging starts (design §5.4).

## Why this gate exists

okaki never resolves a mutable name at download time. Every acquisition runs
against a pinned reference — a commit SHA for `hf:`, a SHA-256 for `url:` —
so the bytes that get staged are the bytes that were reviewed (RT-MOD-001).
A grammar error is an operator typo; an unresolved revision is a repository or
credential condition. Separating them matters because the fixes differ, and
because neither may be silently relaxed: there is no mode that accepts a
bare branch name.

## Procedure

1. Read the reference back exactly as it was submitted:

   ```sh
   curl -s https://127.0.0.1:8443/admin/v1/models | jq '.[].source_ref'
   ```

2. For `OKK-MDL-SRCREF-INVALID`, compare against the three accepted forms:

   ```text
   hf:<owner>/<name>@<revision>      revision mandatory; commit SHA, tag, or branch
   url:<https-url>#<sha256>          https only; fragment is the canonical 64-hex lowercase digest
   local:<path>                      canonicalised inside the approved roots at ingest (SEC-007)
   ```

   Common causes: `hf:owner/name` without `@revision`, a plain `http://` url,
   a truncated or uppercase digest fragment, or a second `#` in the reference.

3. For `OKK-MDL-REVISION-UNRESOLVED`, check the repository and credential:

   - Open the repository on huggingface.co and confirm the branch or tag
     exists and the spelling matches case exactly.
   - If the repository is gated, complete the operator acceptance flow first;
     acquisition fails closed while the credential is absent or unacceptable.
   - If the revision is already a 40-hex commit SHA and this code still
     appears, the resolver and the remote disagree — capture a diagnostic
     bundle and escalate.

4. Resubmit the corrected reference. Rejected requests are written to the
   audit log with the code and the reference as submitted.

## Escalation

Escalate to the model owner with a diagnostic bundle when:

- a reference in a documented accepted form is rejected as invalid (grammar
  defect, blocking against RT-MOD-001);
- an existing, ungated revision consistently fails to pin (resolver defect);
- a gated repository cannot be accepted through the operator flow (credential
  path defect, security-relevant).

Do not resolve any of these by loosening the grammar or skipping the pin.