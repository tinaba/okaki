# Runbook: invalid or inconsistent service configuration

**Codes covered:** `OKK-CPV-0001`

## Symptom
`okakid` exits at startup with an `OKK-CPV-0001` error, or `okakictl config validate`
reports a failure.

## Steps
1. Run `okakictl config validate` — it prints the offending field path and why.
2. Edit the service configuration referenced in the error message. Field-level
   validation is `deny_unknown_fields`: a typo'd key looks like a missing one.
3. Re-run validation before starting the service.
4. If the digest of the root config no longer matches the service config's
   recorded identity, re-run `okakictl config apply` to re-derive it.

## Escalation
If validation passes but startup still fails with `OKK-CPV-0001`, export a
diagnostic bundle (`okakictl diag export`) and attach it to the issue.
