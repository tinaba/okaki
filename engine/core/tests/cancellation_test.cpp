// Cancellation tests (PR-049, RT-API-007 propagation point, RT-SRV-009):
// queue removal, KV reclaim accounting, fail-closed paths, budget checks with
// caller-supplied time, and the ≤2 s timed reclaim test under load driven by
// a real steady clock.
#include <cassert>
#include <chrono>
#include <cstdint>
#include <memory>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/cancellation.h"

using okaki::core::CancelReport;
using okaki::core::CancelStatus;
using okaki::core::CancellationConfig;
using okaki::core::CancellationDeps;
using okaki::core::CancellationCoordinator;
using okaki::core::KvBlockManagerConfig;
using okaki::core::KvStatus;
using okaki::core::PagedKvBlockManager;
using okaki::core::QueuedRequest;
using okaki::core::QueueStatus;
using okaki::core::SchedulerQueue;
using okaki::core::SchedulerQueueConfig;

namespace {

struct Fixture {
    explicit Fixture(std::size_t queue_capacity = 128, std::size_t total_blocks = 64)
        : queue(make_queue_config(queue_capacity)), kv(make_kv_config(total_blocks)) {
        CancellationDeps deps;
        deps.queue = &queue;
        deps.kv = &kv;
        coordinator = std::make_unique<CancellationCoordinator>(deps, CancellationConfig{});
    }
    SchedulerQueue queue;
    PagedKvBlockManager kv;
    std::unique_ptr<CancellationCoordinator> coordinator;

    static SchedulerQueueConfig make_queue_config(std::size_t capacity) {
        SchedulerQueueConfig config;
        config.capacity = capacity;
        return config;
    }
    static KvBlockManagerConfig make_kv_config(std::size_t total_blocks) {
        KvBlockManagerConfig config;
        config.block_bytes = 4096;
        config.total_blocks = total_blocks;
        config.max_blocks_per_slot = 16;
        return config;
    }
};

}  // namespace

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }

    // Fail-closed construction: null deps or an out-of-range budget reject
    // every cancel with InvalidConfig and change nothing.
    {
        SchedulerQueue queue(SchedulerQueueConfig{});
        PagedKvBlockManager kv([] {
            KvBlockManagerConfig config;
            config.block_bytes = 4096;
            config.total_blocks = 8;
            config.max_blocks_per_slot = 4;
            return config;
        }());
        CancellationConfig zero_budget;
        zero_budget.reclaim_budget_ms = 0;
        CancellationCoordinator null_queue(CancellationDeps{}, CancellationConfig{});
        assert(null_queue.cancel_request(1, 0, 0, 0).status == CancelStatus::InvalidConfig);
        CancellationCoordinator zero(CancellationDeps{&queue, &kv}, zero_budget);
        assert(zero.cancel_request(1, 0, 0, 0).status == CancelStatus::InvalidConfig);
        assert(queue.depth() == 0);
        assert(kv.owned_blocks() == 0);
        // Default budget is the documented two seconds (RT-SRV-009).
        CancellationConfig defaults;
        assert(defaults.reclaim_budget_ms == 2000);
    }

    // Queued-only cancel: request leaves the queue, no KV involved.
    {
        Fixture f;
        assert(f.queue.enqueue(QueuedRequest{7, 0}, 0).status == QueueStatus::Ok);
        CancelReport report = f.coordinator->cancel_request(7, 0, 100, 100);
        assert(report.status == CancelStatus::Ok);
        assert(report.removed_from_queue);
        assert(!report.kv_released);
        assert(report.blocks_reclaimed == 0);
        assert(report.within_budget);
        assert(report.error_code.empty());
        assert(f.queue.depth() == 0);
    }

    // Queued + KV-holding cancel: both removals happen, blocks return to the
    // free list, and the report counts them (RT-SRV-009 reclaim side).
    {
        Fixture f;
        assert(f.queue.enqueue(QueuedRequest{9, 0}, 0).status == QueueStatus::Ok);
        auto reserve = f.kv.reserve_slot(9, 5);
        assert(reserve.status == KvStatus::Ok && reserve.granted == 5);
        assert(f.kv.owned_blocks() == 5);
        CancelReport report = f.coordinator->cancel_request(9, 9, 500, 510);
        assert(report.status == CancelStatus::Ok);
        assert(report.removed_from_queue);
        assert(report.kv_released);
        assert(report.blocks_reclaimed == 5);
        assert(report.reclaim_elapsed_ms == 10);
        assert(f.kv.owned_blocks() == 0);
        assert(f.kv.free_blocks() == 64);
        // Whole-pool invariant holds after cancellation reclaim.
        assert(f.kv.audit().consistent);
    }

    // Double-cancel is visible, not silent: an id with no queue entry and no
    // slot reports UnknownRequest and changes nothing.
    {
        Fixture f;
        assert(f.queue.enqueue(QueuedRequest{3, 0}, 0).status == QueueStatus::Ok);
        assert(f.coordinator->cancel_request(3, 0, 0, 0).status == CancelStatus::Ok);
        CancelReport again = f.coordinator->cancel_request(3, 0, 0, 0);
        assert(again.status == CancelStatus::UnknownRequest);
        assert(!again.removed_from_queue);
        assert(!again.kv_released);
    }

    // Cancel of a KV-holding request that already left the queue (dequeued or
    // active in a batch): the slot is still reclaimed.
    {
        Fixture f;
        auto reserve = f.kv.reserve_slot(11, 3);
        assert(reserve.status == KvStatus::Ok);
        CancelReport report = f.coordinator->cancel_request(11, 11, 0, 1);
        assert(report.status == CancelStatus::Ok);
        assert(!report.removed_from_queue);
        assert(report.kv_released && report.blocks_reclaimed == 3);
    }

    // Budget accounting with caller-supplied time: a reclaim that consumed
    // more than the budget reports OverBudget (fail-closed visibility).
    {
        Fixture f;
        assert(f.queue.enqueue(QueuedRequest{5, 0}, 0).status == QueueStatus::Ok);
        CancelReport report = f.coordinator->cancel_request(5, 0, 0, 2001);
        assert(report.status == CancelStatus::OverBudget);
        assert(report.removed_from_queue);  // removal still happened
        assert(!report.within_budget);
    }

    // Budget boundary is inclusive: exactly 2000 ms is within budget.
    {
        Fixture f;
        assert(f.queue.enqueue(QueuedRequest{6, 0}, 0).status == QueueStatus::Ok);
        CancelReport report = f.coordinator->cancel_request(6, 0, 1000, 3000);
        assert(report.status == CancelStatus::Ok);
        assert(report.reclaim_elapsed_ms == 2000);
        assert(report.within_budget);
    }

    // A rolled-back caller clock (now < start) saturates at 0, never wraps.
    {
        Fixture f;
        assert(f.queue.enqueue(QueuedRequest{8, 0}, 0).status == QueueStatus::Ok);
        CancelReport report = f.coordinator->cancel_request(8, 0, 100, 50);
        assert(report.status == CancelStatus::Ok);
        assert(report.reclaim_elapsed_ms == 0);
        assert(report.within_budget);
    }

    // Timed reclaim test under load (RT-SRV-009, AC-010 cancellation timing):
    // a deep queue plus many KV-holding slots, cancelled through the real
    // steady clock; every cancel and the full sweep must complete well inside
    // the two-second budget.
    {
        Fixture f(128, 64);
        // Fill the queue and spread reservations over slots (bounded pool).
        for (std::uint64_t id = 1; id <= 100; ++id) {
            assert(f.queue.enqueue(QueuedRequest{id, static_cast<std::uint8_t>(id % 8)}, id).status ==
                   QueueStatus::Ok);
        }
        std::uint64_t reserved = 0;
        for (std::uint64_t id = 101; id <= 160; ++id) {
            if (f.kv.reserve_slot(id, 1).status == KvStatus::Ok) {
                ++reserved;
            }
        }
        assert(reserved > 0);
        const auto start = std::chrono::steady_clock::now();
        std::size_t cancelled = 0;
        for (std::uint64_t id = 1; id <= 160; ++id) {
            const bool had_slot = f.kv.blocks_owned(id) > 0;
            const auto t0 = std::chrono::steady_clock::now();
            CancelReport report = f.coordinator->cancel_request(
                id, had_slot ? id : 0,
                static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(t0.time_since_epoch()).count()),
                static_cast<std::uint64_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(t0.time_since_epoch()).count()));
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0);
            assert(elapsed <= std::chrono::milliseconds(2000));
            if (report.status == CancelStatus::Ok || report.status == CancelStatus::OverBudget) {
                ++cancelled;
            }
        }
        const auto total = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start);
        assert(cancelled == 100 + reserved);
        assert(f.queue.depth() == 0);
        assert(f.kv.owned_blocks() == 0);
        assert(f.kv.audit().consistent);
        // Generous headroom assertion: the synchronous sweep of 160 cancels
        // must not come close to the two-second bound.
        assert(total <= std::chrono::milliseconds(2000));
    }

    return 0;
}