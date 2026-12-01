# Runbook: thermal / VRAM reserve drift

**Codes covered:** (reported as `ThermalReserveDriftEvent`, DOC-004 §5)

## Symptom
okaki reports reserve drift: the reserved headroom for thermal/power derating
no longer matches the observed behavior of the GPU, or plans are downgraded to
`DEGRADED_VRAM` when they previously ran `FULL_GPU`.

## Steps
1. `okakictl status` shows the current reserve watermark and recent drift events.
2. Check the physical environment: ambient temperature, chassis airflow, and
   whether the GPU is sharing the PCIe slot/CPU with other heat sources.
3. Check for driver power-limit changes (`nvidia-smi -q -d POWER`); a lower
   power limit derates clocks and shifts observed headroom.
4. Let okaki relearn: drift events feed the reserve model over time; keep the
   machine running representative workloads for a session.

## Escalation
If drift keeps growing monotonically (thermal runaway), stop workloads and
inspect cooling. Log the drift event history in the issue.
