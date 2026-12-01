# OKK-SEC-0102 — engine instance token check failed

## What happened

Every gRPC request to the engine (`Lifecycle`, `Diagnostics`) must carry the
per-instance token that the control plane handed to the engine process on its
stdin as `x-okaki-instance-token`. This code is raised when the header is
missing or does not match the current token. The gRPC channel binds to
loopback only; the token exists to make "some other process on this machine"
an explicit authentication failure rather than ambient trust (SEC-005).

## Symptoms

- gRPC `UNAUTHENTICATED` status with text naming `OKK-SEC-0102`.
- Only seen when a client that is not the control plane (or a stale control
  plane after an engine restart) calls the engine port directly.

## Resolution

1. **Do not talk to the engine directly.** All supported operations go
   through `okakid` / `okakictl`.
2. If you see this while only using supported commands, the supervisor and
   the engine disagree about the current instance; restart the service:

   ```
   okakictl service restart
   ```

   A fresh instance token is generated and distributed on each engine spawn.
3. If it recurs immediately, collect a diagnostic bundle and report it; do
   not attempt to reuse or rotate tokens manually.
