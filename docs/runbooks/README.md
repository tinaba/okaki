# Runbooks

Operator procedures for okaki. Every error code in `schema/errors.yaml` names
its runbook (`runbook:` field), and the CI link gate (development plan PR-005)
fails if any referenced runbook is missing, if a runbook is orphaned, or if an
`OKK-*` code appears in code without a registry entry and runbook.

| Runbook | Codes covered |
|---|---|
| [config-invalid.md](config-invalid.md) | `OKK-CPV-0001` |
| [sec-bind-loopback.md](sec-bind-loopback.md) | `OKK-SEC-0101` |
| [service-lock-conflict.md](service-lock-conflict.md) | `OKK-SVC-0102` |
| [engine-binary-missing.md](engine-binary-missing.md) | `OKK-ENG-BINARY-MISSING` |
| [engine-start-failed.md](engine-start-failed.md) | `OKK-ENG-START-FAILED`, `OKK-BOOT-RACE` |
| [engine-crash-hang.md](engine-crash-hang.md) | `OKK-ENG-CRASH`, `OKK-ENG-HANG` |
| [queue-overload.md](queue-overload.md) | `OKK-SRV-OVERLOADED` |
| [queue-wait-timeout.md](queue-wait-timeout.md) | `OKK-SRV-WAIT-TIMEOUT` |
| [sampling-rejected.md](sampling-rejected.md) | `OKK-SRV-SAMPLE-INVALID` |
| [constrained-decode-rejected.md](constrained-decode-rejected.md) | `OKK-SRV-CONSTRAINT-REJECTED` |
| [kv-cache-ownership.md](kv-cache-ownership.md) | `OKK-SRV-KV-OWNERSHIP` |
| [model-gguf-rejected.md](model-gguf-rejected.md) | `OKK-MDL-GGUF-NOT-GGUF`, `OKK-MDL-GGUF-MALFORMED`, `OKK-MDL-GGUF-TOO-LARGE` |
| [model-load-locator-rejected.md](model-load-locator-rejected.md) | `OKK-MDL-LOCATOR-ABSENT`, `OKK-MDL-DIGEST-MISMATCH` |
| [model-source-ref-rejected.md](model-source-ref-rejected.md) | `OKK-MDL-SRCREF-INVALID`, `OKK-MDL-REVISION-UNRESOLVED` |
| [model-precheck-rejected.md](model-precheck-rejected.md) | `OKK-MDL-CAPACITY-INSUFFICIENT`, `OKK-MDL-FORMAT-UNSUPPORTED`, `OKK-MDL-LICENSE-UNDECLARED`, `OKK-MDL-GATE-ACCEPTANCE-REQUIRED` |
| [admission-dry-run-rejected.md](admission-dry-run-rejected.md) | `OKK-ADM-0002` |
| [admission-history-storage.md](admission-history-storage.md) | `OKK-ADM-0003`, `OKK-ADM-0004` |
| [sec-path-escape.md](sec-path-escape.md) | `OKK-SEC-0103` |
| [chat-template-rejected.md](chat-template-rejected.md) | `OKK-TPL-UNSUPPORTED`, `OKK-TPL-LIMIT`, `OKK-TPL-MALFORMED` |
| [model-registration-rejected.md](model-registration-rejected.md) | `OKK-MDL-REG-MANIFEST-INVALID`, `OKK-MDL-REG-FILE-ABSENT`, `OKK-MDL-REG-DIGEST-MISMATCH`, `OKK-MDL-REG-CONFLICT`, `OKK-MDL-REG-IO` |
| [model-summary-cache.md](model-summary-cache.md) | `OKK-MDL-SUMMARY-INVALID` |
| [model-staging-cleanup.md](model-staging-cleanup.md) | `OKK-MDL-STAGING-ID-INVALID`, `OKK-MDL-STAGING-ABSENT`, `OKK-MDL-STAGING-CORRUPT` |
| [credential-intake.md](credential-intake.md) | `OKK-CRED-CONFIG-KEY`, `OKK-CRED-MISSING`, `OKK-CRED-BEARER-REUSED` |
| [quarantine.md](quarantine.md) | operational state (design §7.2.6) |
| [compat-fail-closed.md](compat-fail-closed.md) | admission marker (REF-008) |
| [thermal-reserve-drift.md](thermal-reserve-drift.md) | drift events (DOC-004 §5) |

Conventions: each runbook starts with **Codes covered**, then Symptom, Why
(where non-obvious), Steps, and Escalation. Keep them short, ordered, and
copy-pasteable.
