# Runbook: engine binary missing or unloadable

**Codes covered:** `OKK-ENG-BINARY-MISSING`

## Symptom
Engine actions fail with `OKK-ENG-BINARY-MISSING`; no engine process was ever
attempted (raised by the control plane's pre-spawn probe — design §5.1 PB-05).

## Steps
1. `okakictl status` and `okakictl version` — the expected engine build is shown.
2. Verify the installation is intact (package manager verify / repair, or
   reinstall). Do **not** copy engine binaries between machines: DLL
   dependencies and certified builds are installation-scoped.
3. If an AV or disk tool quarantined files, restore from installation media
   and add the documented install directory to its allowlist.
4. Restart the service and retry.

## Escalation
If a fresh install still reports this, export a diagnostic bundle (it works
without a live engine) and file an issue with the watermark shown in it.
