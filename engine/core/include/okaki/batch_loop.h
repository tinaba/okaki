// Continuous batching loop policy (design §7.2, RT-SRV-003): composes the
// next micro-batch from the bounded scheduler queue (PR-045 surface) with
// atomic KV reservations from the paged block manager (PR-044 surface).
// Admission is strict-order: the queue head is admitted only when its whole
// KV reservation can be granted atomically; otherwise it stays queued with
// its original arrival position (design §7.1: "atomic or the request stays
// queued") and composition stops, so no partial batch state exists. The
// blocking code feeds the control-plane overload path (RT-SRV-008, PR-050).
// Vendor-neutral pure logic: time is caller-supplied in monotonic
// milliseconds, so the policy is deterministic under test.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "okaki/kv_block_manager.h"
#include "okaki/scheduler_queue.h"

namespace okaki::core {

// Loop geometry. Validated at construction; an unusable value fails closed
// (every submit rejects and compose_step returns an empty plan).
struct BatchLoopConfig {
    // Maximum requests in one composed micro-batch (design §7.2). Range
    // [1, 256]; the engine wiring picks the serving slot count.
    std::size_t max_batch_size = 8;
};

// One admitted request: its KV reservation was granted atomically, it left
// the queue, and it became an active slot. The KV slot id equals the
// request id (one inference slot per request; design §7.2).
struct BatchAdmission {
    std::uint64_t request_id = 0;
    std::uint64_t slot_id = 0;
    std::size_t kv_blocks = 0;
};

// Outcome of one composition step.
struct BatchStepPlan {
    // Admissions in scheduler order, bounded by max_batch_size.
    std::vector<BatchAdmission> admitted;
    // Waiters removed by the wait-timeout sweep (RT-SRV-006), ascending by
    // request id; each maps to OKK-SRV-WAIT-TIMEOUT at the API.
    std::vector<std::uint64_t> timed_out;
    // Registry code for the timeouts above; empty when none expired.
    std::string timeout_error_code;
    // Non-empty when the queue head could not be admitted this step: the
    // head stays queued and nothing was partially admitted. Capacity
    // exhaustion carries OKK-SRV-OVERLOADED, which the control plane turns
    // into 429 + Retry-After (RT-SRV-008/012, PR-050).
    std::string blocked_error_code;
};

class ContinuousBatchLoop {
  public:
    ContinuousBatchLoop(SchedulerQueueConfig queue_config, KvBlockManagerConfig kv_config,
                        BatchLoopConfig loop_config);

    // False when the loop geometry was unusable (fail closed).
    bool config_valid() const noexcept { return config_valid_; }

    const SchedulerQueue& queue() const noexcept { return queue_; }
    const PagedKvBlockManager& kv() const noexcept { return kv_pool_; }

    // Adds a request to the bounded queue together with the KV block count
    // its atomic admission reservation needs. `kv_blocks` must be within
    // [1, kv max_blocks_per_slot]: a request that could never be satisfied
    // would stall the strict-order head forever, so it fails closed here
    // instead of dead-locking the queue. Queue-full carries
    // OKK-SRV-OVERLOADED for the control-plane 429 path (RT-SRV-008).
    QueueEnqueueResult submit(const QueuedRequest& request, std::size_t kv_blocks,
                              std::uint64_t now_ms);

    // Composes the next micro-batch: sweeps wait-timeout expiries (they
    // leave the queue), then admits queue heads in scheduler order while
    // batch room and free KV blocks allow. The first reservation that cannot
    // be granted atomically stops composition; that request stays queued.
    BatchStepPlan compose_step(std::uint64_t now_ms);

    // Finishes or cancels an admitted request (RT-SRV-009): releases its KV
    // blocks back to the pool after the ownership audit. An id that is not
    // an active slot reports UnknownSlot and changes nothing.
    KvReleaseResult complete(std::uint64_t request_id);

    // Number of admitted (active) slots; observable for RT-SRV-011 metrics.
    std::size_t active_slots() const noexcept { return kv_pool_.slot_count(); }

  private:
    // Per-request admission reservation size, from submit() until admission.
    std::size_t blocks_of(std::uint64_t request_id) const noexcept;

    bool config_valid_ = false;
    BatchLoopConfig loop_config_;
    SchedulerQueue queue_;
    PagedKvBlockManager kv_pool_;
    std::vector<std::pair<std::uint64_t, std::size_t>> pending_blocks_;
};

}  // namespace okaki::core