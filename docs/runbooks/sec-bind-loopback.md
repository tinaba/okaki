# Runbook: listener bind outside loopback rejected

**Codes covered:** `OKK-SEC-0101`

## Symptom
The control plane refuses to start and logs `OKK-SEC-0101`.

## Why
okaki serves inference only on loopback (SEC-001). Binding a routable address
is rejected at startup, not warned about.

## Steps
1. Check the configured listen address in the service configuration.
2. Set it to a loopback address (`127.0.0.1` / `::1`).
3. To expose okaki beyond the machine, place a documented reverse proxy on the
   host that terminates TLS and forwards to the loopback port. Authentication
   and rate limiting belong to that component.

## Escalation
There is no supported override for this code. Requests for a non-loopback
mode are product decisions — file an issue.
