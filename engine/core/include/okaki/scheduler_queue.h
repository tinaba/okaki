// Scheduler request queue (design §7.1, RT-SRV-004..007, AC-010): the
// bounded, priority-classed wait queue in front of the batching loop. The
// pool is bounded (unbounded queues are prohibited, RT-SRV-004) with the
// documented default of 128 (RT-SRV-005); selection is FIFO within the
// effective priority class, where long waits are promoted one class per
// aging step so the oldest waiter can never starve (RT-SRV-007). Queue-wait
// expiry (default 30 s, RT-SRV-006) is swept on every dequeue and reported
// as structured timeouts (OKK-SRV-WAIT-TIMEOUT); cancellation removes a
// request from the queue (RT-SRV-009 queue side; the reclaim clock is
// verified by PR-049). Time is caller-supplied in monotonic milliseconds so
// the policy is deterministic under test.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace okaki::core {

// Queue geometry. Every field is validated at construction; out-of-range
// values fail closed (the configured range is enforced at parse time per
// design §7.1, and the constructor is the engine-side backstop).
struct SchedulerQueueConfig {
    // Bounded queue depth. Documented safe range: [1, 4096]; default 128
    // (RT-SRV-005).
    std::size_t capacity = 128;
    // Maximum queue-wait before structured timeout. Range [1000, 300000] ms;
    // default 30000 (RT-SRV-006).
    std::uint64_t wait_timeout_ms = 30000;
    // A waiter is promoted one priority class per this many ms of wait
    // (starvation bound, RT-SRV-007). Range [100, 60000] ms.
    std::uint64_t aging_step_ms = 5000;
};

// Highest numbered priority class the queue understands (0 = highest).
inline constexpr std::uint8_t kTopPriorityClass = 0;
inline constexpr std::uint8_t kMaxPriorityClass = 7;

struct QueuedRequest {
    std::uint64_t request_id = 0;
    // 0 (highest) .. kMaxPriorityClass; anything above fails closed.
    std::uint8_t priority_class = 0;
};

enum class QueueStatus : std::uint8_t {
    Ok,
    InvalidConfig,     // construction-time geometry was not usable
    InvalidRequest,    // duplicate id or class above the maximum
    QueueFull,         // bounded queue is at capacity (RT-SRV-004/008)
    UnknownRequest,    // cancel() on an id that is not queued
};

struct QueueEnqueueResult {
    QueueStatus status = QueueStatus::InvalidConfig;
    // Registry code name on failure, empty on success.
    std::string error_code;
};

struct QueueDequeueResult {
    QueueStatus status = QueueStatus::Ok;
    // False when the queue is empty after sweeping expired waiters.
    bool dequeued = false;
    QueuedRequest request;
    // Waiters removed by the wait-timeout sweep (RT-SRV-006), ascending by
    // request id; each maps to OKK-SRV-WAIT-TIMEOUT at the API.
    std::vector<std::uint64_t> expired;
    // Registry code name when expired is non-empty, empty otherwise.
    std::string timeout_error_code;
};

// Non-mutating view of what dequeue_next would do (design §7.2 composition
// step): the request selection under current aging, plus the wait-timeout
// expiry set at `now_ms`. Expiries are reported but NOT removed; the caller
// removes them via cancel(). This lets the batching loop inspect and reserve
// KV capacity before committing to removal, so a request whose reservation
// cannot be granted atomically stays queued with its original arrival
// position (no aging-clock reset via re-enqueue).
struct QueuePeekResult {
    QueueStatus status = QueueStatus::InvalidConfig;
    // False when the queue holds no (non-expired) request.
    bool has_next = false;
    QueuedRequest request;
    // Waiters whose wait has reached the timeout at `now_ms` (RT-SRV-006),
    // ascending by request id; the queue is unchanged.
    std::vector<std::uint64_t> expired;
    // Registry code name when expired is non-empty, empty otherwise.
    std::string timeout_error_code;
};

class SchedulerQueue {
public:
    explicit SchedulerQueue(SchedulerQueueConfig config);

    const SchedulerQueueConfig& config() const noexcept { return config_; }
    std::size_t depth() const noexcept { return entries_.size(); }
    std::size_t capacity() const noexcept { return config_.capacity; }
    // Number of waiters with a given request id (0 or 1).
    bool is_queued(std::uint64_t request_id) const noexcept;

    // Adds a request when the bounded queue has room; a full queue rejects
    // with QueueFull (the control plane turns this into 429 + Retry-After,
    // RT-SRV-008, PR-050) and nothing changes.
    QueueEnqueueResult enqueue(QueuedRequest request, std::uint64_t now_ms);

    // Removes a queued request (cancellation, RT-SRV-009 queue side).
    QueueStatus cancel(std::uint64_t request_id);

    // Sweeps wait-timeout expiries at `now_ms`, then selects the next
    // request: lowest effective priority class (class promoted by aging),
    // FIFO by arrival within equal effective class.
    QueueDequeueResult dequeue_next(std::uint64_t now_ms);

    // Reports the same selection and expiry set as dequeue_next without
    // mutating the queue; removal is left to cancel().
    QueuePeekResult peek_next(std::uint64_t now_ms) const;

private:
    struct Entry {
        QueuedRequest request;
        std::uint64_t enqueued_ms = 0;
        std::uint64_t arrival_seq = 0;
    };
    // Effective class after aging promotion; saturates at kTopPriorityClass.
    std::uint8_t effective_class(const Entry& entry, std::uint64_t now_ms) const noexcept;

    SchedulerQueueConfig config_;
    std::vector<Entry> entries_;  // bounded by capacity; arrival order kept
    std::uint64_t next_arrival_ = 0;
};

}  // namespace okaki::core