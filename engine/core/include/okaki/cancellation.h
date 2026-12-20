// Request cancellation (design §7.1 "cancellation removes from queue or
// batch; block release within 2 s", RT-SRV-009; stream-close propagation
// RT-API-007): the engine-side cancellation path invoked when the control
// plane closes an inference stream. One cancel call performs both removals -
// the queued wait (SchedulerQueue) and the reserved KV cache (slot release) -
// and reports whether the reclaim finished inside the two-second budget.
// Fail closed: a KV release that fails its ownership audit is surfaced, never
// swallowed; a cancel for an id with no queue entry and no slot is reported as
// UnknownRequest so double-cancel is visible instead of silent. Time is
// caller-supplied in monotonic milliseconds (same convention as the queue) so
// the budget check is deterministic under test; the timed reclaim test drives
// the same path from a real steady clock.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "okaki/kv_block_manager.h"
#include "okaki/scheduler_queue.h"

namespace okaki::core {

// Non-owning collaborators; both must outlive the coordinator.
struct CancellationDeps {
    SchedulerQueue* queue = nullptr;
    PagedKvBlockManager* kv = nullptr;
};

struct CancellationConfig {
    // Reclaim budget from stream close to fully reclaimed KV, in monotonic
    // milliseconds (RT-SRV-009). Range [1, 60000]; default 2000. A zero or
    // out-of-range value fails closed at construction.
    std::uint64_t reclaim_budget_ms = 2000;
};

enum class CancelStatus : std::uint8_t {
    Ok,                // cancellation completed; see report for what was removed
    InvalidConfig,     // construction-time config/deps were not usable
    UnknownRequest,    // neither queued nor holding a slot (double-cancel)
    ReclaimFailed,     // KV release refused (e.g. ownership audit); not latched here
    OverBudget,        // reclaim completed but past the two-second budget
};

struct CancelReport {
    CancelStatus status = CancelStatus::InvalidConfig;
    // True when the request was sitting in the queue and was removed.
    bool removed_from_queue = false;
    // True when a slot was given and its KV blocks were released.
    bool kv_released = false;
    // Blocks returned to the free list (0 unless kv_released).
    std::size_t blocks_reclaimed = 0;
    // Caller-measured elapsed ms from the cancel start timestamp to reclaim
    // completion (both supplied by the caller; monotonic).
    std::uint64_t reclaim_elapsed_ms = 0;
    // True when reclaim_elapsed_ms <= config.reclaim_budget_ms.
    bool within_budget = true;
    // Registry code name on failure (OKK-SRV-KV-OWNERSHIP / OKK-SRV-OVERLOADED
    // passthrough from the KV manager), empty on success.
    std::string error_code;
};

class CancellationCoordinator {
public:
    // Rejects (InvalidConfig) when deps are null or the budget is out of the
    // documented range; every cancel() then fails closed with InvalidConfig.
    CancellationCoordinator(CancellationDeps deps, CancellationConfig config);

    const CancellationConfig& config() const noexcept { return config_; }

    // Cancels one request. `slot_id` may be 0 when the request never received
    // a KV slot (still queued only); otherwise the slot is released after the
    // queue removal. `start_ms`/`now_ms` are caller-monotonic timestamps used
    // only for the budget accounting; the removals themselves are synchronous
    // and unbounded only by the structures they touch, so in practice the
    // reclaim completes within the same call.
    CancelReport cancel_request(std::uint64_t request_id, std::uint64_t slot_id,
                                std::uint64_t start_ms, std::uint64_t now_ms);

private:
    bool config_usable_() const noexcept;

    CancellationDeps deps_;
    CancellationConfig config_;
};

}  // namespace okaki::core