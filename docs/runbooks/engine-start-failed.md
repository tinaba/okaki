# Runbook: engine started but handshake failed

**Codes covered:** `OKK-ENG-START-FAILED`, `OKK-BOOT-RACE`

## Symptom
The engine process appears and disappears, or never becomes ready;
`OKK-ENG-START-FAILED` is reported (spawned but failed init before handshake —
PB-05). `OKK-BOOT-RACE` (warn) means a same-version engine without a held
startup lease was reaped at startup.

## Steps
1. Read the engine event history: `okakictl engine events --limit 50`.
2. Check driver state (`nvidia-smi`); an out-of-date or half-updated driver is
   the most common init failure. Reboot after driver updates.
3. Confirm no third-party process spawns okaki engines; `OKK-BOOT-RACE`
   recurring at every startup points at one (scheduled task, container
   entrypoint, etc.).
4. Retry once after a service restart.

## Escalation
Repeated failures: export a diagnostic bundle including the engine stderr tail
and file an issue.
