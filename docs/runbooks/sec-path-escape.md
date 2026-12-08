# Runbook: model or staging path rejected as an escape

**Codes covered:** `OKK-SEC-0103`

## Symptom
Registering, importing, or serving a model fails with `OKK-SEC-0103`, and the
audit entry names the rejected path and reason.

## Why
okaki reads model files only from operator-approved roots (SEC-007). A path
that contains `..`, a drive or device prefix, an alternate data stream, a
symbolic link or junction, or that canonicalises outside every approved root
is rejected before the file is opened. Extraction of a model archive applies
the same rule to every member name.

## Steps
1. Read the reason in the audit entry. `parent traversal`,
   `alternate data stream`, `device or extended-length prefix`, and
   `symbolic link or junction in the path` all point at the path itself.
   `outside every approved root` points at the configured roots.
2. For a traversal, device, or data-stream reason, re-point the model at the
   real location inside an approved root. Do not "fix" the path by adding a
   symlink that leads back out.
3. For a reparse-point reason, replace the link or junction with the real
   directory, or copy the model into the root.
4. For `outside every approved root`, decide whether the directory is meant to
   be trusted. If it is, add it to the approved roots in the service
   configuration and restart; if it is not, leave it out.
5. If no root is configured at all, the control plane fails closed at startup.
   Configure at least one root before importing a model.

## Escalation
There is no supported override that widens containment for a single request.
A deployment that genuinely needs a path outside the roots is a configuration
change, not a flag. Suspect a hostile model archive or an unexpected symlink
inside an approved root: export a diagnostic bundle and file a security issue.