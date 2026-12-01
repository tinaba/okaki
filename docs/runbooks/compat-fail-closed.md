# Runbook: compatibility gate fail-closed

**Codes covered:** (fail-closed marker `compat_fail_closed` in admission results,
REF-008; surfaced through `okakictl compat status`)

## Symptom
Admission returns no plan and marks `compat_fail_closed`; `okakictl compat
status` reports a mismatch between installed and certified components.

## Why
okaki refuses to admit work when the installed components (driver, engine
build, backend operation route) fall outside the certified compatibility
matrix. This is intended behavior (REF-008): a wrong combination may corrupt
results rather than merely fail loudly.

## Steps
1. `okakictl compat status -v` — shows detected vs expected versions and the
   matrix revision.
2. Apply the remediation the tool prints (usually: update the driver to the
   certified range, or revert an engine update).
3. The developer-mode override exists for matrix development only; it is
   audited, invalidates certification, and never applies silently.

## Escalation
If the certified matrix lacks an entry for hardware that should be supported,
file an issue requesting certification for that component combination.
