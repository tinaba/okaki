# Runbook: staging maintenance (`OKK-MDL-STAGING-*`)

Codes: `OKK-MDL-STAGING-REQUEST-MALFORMED`, `OKK-MDL-STAGING-ID-INVALID`,
`OKK-MDL-STAGING-ABSENT`, `OKK-MDL-STAGING-CORRUPT`.
KB references: OKK-KB-0037 / 0038 / 0039 / 0040.

Staging holds in-progress model downloads (design §8 step 3). Staged content
is content-addressed (`<staging-root>/<digest[0..2]>/<digest>/`), invisible to
model listing, and resumable only at verified boundaries (RT-MOD-003/004/009).

## 1. Discover stale or corrupt entries

```text
GET /admin/v1/staging
```

Each entry reports `id`, `state` (`resumable` | `corrupt`), `verified_bytes`,
`bytes_on_disk`, `age_seconds`, and `stale`. Entries whose resume record is
older than the retention window (7 days) are marked `stale` — cleanup
candidates. Corrupt entries are always listed: discoverability is what makes
them removable.

## 2. Remove an entry (audited)

```text
DELETE /admin/v1/staging/{content-digest}
Body: {"confirm": true}
```

Removal is recorded in the hash-chained audit log (`staging.remove`) with the
reclaimed byte count. Destructive-confirmation rules apply (RT-ADMGT-003):
without `confirm: true` the call is rejected and audited.

## 3. Per-code procedure

### `OKK-MDL-STAGING-REQUEST-MALFORMED` (400)

The request body was not valid JSON for this endpoint, or carried fields the
endpoint does not define (including array-shaped bodies — only the object form
with the named `confirm` field parses). Nothing was changed.

1. Re-send the request with `Content-Type: application/json` and a body of
   `{"confirm": true}` (removal) matching the endpoint schema exactly.
2. If this code repeats from an external caller, check the audit log — the
   rejection is audited like every other staging-maintenance outcome.

### `OKK-MDL-STAGING-ID-INVALID` (422)

The identifier was not a 64-character lowercase hex digest. This is a caller
bug or an injection attempt; no path was touched.

1. Fix the caller to use the digest the acquisition recorded.
2. If the source is external input, treat it as a security event and check the
   audit log for repeated attempts.

### `OKK-MDL-STAGING-ABSENT` (404)

Nothing is staged under that digest — usually benign (already committed or
removed). List staging entries to confirm, and only investigate if an
acquisition believes it staged content under that digest.

### `OKK-MDL-STAGING-CORRUPT` (409)

The resume record or data file cannot be trusted (non-contiguous chunks,
digest mismatch, data shorter than the record). Staged content is never
repaired in place:

1. `GET /admin/v1/staging` to confirm the entry and its corrupt state.
2. `DELETE /admin/v1/staging/{id}` with `confirm: true` (audited).
3. Restart the acquisition; it re-downloads from offset 0 into a fresh entry.

## 4. Escalation

If entries reappear as corrupt after removal, or the staging root shows
entries that no acquisition started, capture a diagnostics bundle and check
disk health — repeated corruption usually indicates failing storage.