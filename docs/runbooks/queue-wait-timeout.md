# Runbook: queue wait timeout

**Codes covered:** `OKK-SRV-WAIT-TIMEOUT`

## Symptom
Clients receive a structured timeout (`408`) with `OKK-SRV-WAIT-TIMEOUT`:
their request waited in the bounded scheduler queue longer than the configured
queue-wait timeout (default 30 s, RT-SRV-006) without reaching a batch slot,
and was removed from the queue.

## Steps
1. Check queue pressure: `GET /metrics` queue depth vs the configured bound
   (default 128) and the dequeue rate over the symptom window.
2. Sustained timeouts with a full queue mean offered load exceeds serving
   capacity: reduce client concurrency, or raise the queue bound within the
   documented safe range if latency budgets allow.
3. Sustained timeouts with low queue depth point at a stalled batch loop or
   stuck active slots: check engine health (`/readyz`) and whether decode is
   progressing before restarting anything.
4. Timeouts clustered on long-context requests are expected when the KV pool
   is the binding constraint; the scheduler keeps them queued until either a
   slot frees or the timeout fires.

## Escalation
A timeout with an idle engine and an empty queue is a scheduler defect:
capture `/metrics`, the engine event log, and file an issue referencing
`RT-SRV-006` and design §7.1.