// Continuous batching loop tests (PR-046, RT-SRV-003): strict-order
// micro-batch composition, atomic KV reservation or stay queued, wait-timeout
// sweep, completion release, and a deterministic churn run over the loop
// invariants.
#include <cstdint>
#include <string>
#include <vector>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/batch_loop.h"

using okaki::core::BatchLoopConfig;
using okaki::core::ContinuousBatchLoop;
using okaki::core::KvBlockManagerConfig;
using okaki::core::KvStatus;
using okaki::core::QueueEnqueueResult;
using okaki::core::QueueStatus;
using okaki::core::QueuedRequest;
using okaki::core::SchedulerQueueConfig;

namespace {

constexpr std::uint64_t kT0 = 1000;

SchedulerQueueConfig make_queue_config(std::size_t capacity = 16) {
    SchedulerQueueConfig config;
    config.capacity = capacity;
    config.wait_timeout_ms = 1000;
    config.aging_step_ms = 5000;
    return config;
}

KvBlockManagerConfig make_kv_config(std::size_t total, std::size_t per_slot) {
    KvBlockManagerConfig config;
    config.block_bytes = 1ULL << 20;
    config.total_blocks = total;
    config.max_blocks_per_slot = per_slot;
    return config;
}

ContinuousBatchLoop make_loop(std::size_t total_blocks, std::size_t per_slot,
                              std::size_t max_batch, std::size_t capacity = 16) {
    return ContinuousBatchLoop(make_queue_config(capacity), make_kv_config(total_blocks, per_slot),
                               BatchLoopConfig{max_batch});
}

// Invariants that must hold after every composition step: the pool audit is
// consistent, no request is both queued and active, and admission order is
// strictly ascending per step within one class run (checked by callers).
void check_invariants(const ContinuousBatchLoop& loop) {
    assert(loop.kv().audit().consistent);
    assert(loop.kv().free_blocks() + loop.kv().owned_blocks() == loop.kv().config().total_blocks);
    assert(loop.active_slots() == loop.kv().slot_count());
}

// Composition, timeout sweep, and release under deterministic pseudo-random
// interleaving (no RNG dependency); asserts the loop invariants each step.
void churn_run() {
    ContinuousBatchLoop loop(make_queue_config(24), make_kv_config(48, 6), BatchLoopConfig{4});
    assert(loop.config_valid());
    std::uint64_t next_id = 1;
    std::vector<std::uint64_t> admitted;
    unsigned seed = 987654321u;
    for (int step = 0; step < 3000; ++step) {
        seed = seed * 1103515245u + 12345u;
        const unsigned choice = (seed >> 16) % 10u;
        const std::uint64_t now = kT0 + static_cast<std::uint64_t>(step) * 137u;
        if (choice < 5u) {
            const std::size_t want = (seed >> 8) % 6u + 1u;
            QueuedRequest request;
            request.request_id = next_id;
            request.priority_class = static_cast<std::uint8_t>((seed >> 8) % 8u);
            const QueueEnqueueResult res = loop.submit(request, want, now);
            // A full bounded queue rejects (RT-SRV-004); that is an expected
            // outcome under churn, everything else is a loop defect.
            assert(res.status == QueueStatus::Ok || res.status == QueueStatus::QueueFull);
            ++next_id;
        } else if (choice < 8u || admitted.empty()) {
            const auto plan = loop.compose_step(now);
            check_invariants(loop);
            for (const auto& id : plan.timed_out) {
                assert(!loop.queue().is_queued(id));
            }
            // A blocked head always carries a registry code and stays queued
            // (the head-of-line stop keeps the queue non-empty).
            if (!plan.blocked_error_code.empty()) {
                assert(plan.blocked_error_code == "OKK-SRV-OVERLOADED" ||
                       plan.blocked_error_code == "OKK-SRV-KV-OWNERSHIP");
                assert(loop.queue().depth() >= 1);
            }
            for (const auto& entry : plan.admitted) {
                assert(entry.slot_id == entry.request_id);
                assert(!loop.queue().is_queued(entry.request_id));
                admitted.push_back(entry.request_id);
            }
        } else {
            const std::size_t before = admitted.size();
            const std::uint64_t slot = admitted[(seed >> 4) % before];
            const auto res = loop.complete(slot);
            assert(res.status == KvStatus::Ok);
            assert(res.released > 0);
            admitted.erase(admitted.begin() + static_cast<long>((seed >> 4) % before));
        }
    }
    // Drain everything: the clock jumps past the churn window so every
    // waiter times out, and every active slot releases back to the pool.
    for (int step = 0; step < 64 && (loop.queue().depth() > 0 || loop.active_slots() > 0); ++step) {
        const std::uint64_t now = kT0 + 10000000u + static_cast<std::uint64_t>(step) * 2000u;
        const auto plan = loop.compose_step(now);
        for (const auto& entry : plan.admitted) {
            admitted.push_back(entry.request_id);
        }
    }
    while (!admitted.empty()) {
        const auto res = loop.complete(admitted.back());
        assert(res.status == KvStatus::Ok);
        admitted.pop_back();
    }
    check_invariants(loop);
    assert(loop.kv().free_blocks() == loop.kv().config().total_blocks);
    assert(loop.queue().depth() == 0);
}

}  // namespace

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }

    // Unusable loop geometry fails closed: submits reject, steps compose
    // nothing, and the queue stays untouched.
    {
        ContinuousBatchLoop loop(make_queue_config(), make_kv_config(8, 4), BatchLoopConfig{0});
        assert(!loop.config_valid());
        QueuedRequest request;
        request.request_id = 1;
        const QueueEnqueueResult res = loop.submit(request, 1, kT0);
        assert(res.status == QueueStatus::InvalidConfig);
        assert(loop.queue().depth() == 0);
        assert(loop.compose_step(kT0).admitted.empty());
    }

    // Reservation sizes outside [1, per-slot bound] fail closed at submit:
    // a permanently unsatisfiable request must not be able to stall the head.
    {
        ContinuousBatchLoop loop = make_loop(8, 4, 4);
        assert(loop.config_valid());
        QueuedRequest request;
        request.request_id = 1;
        assert(loop.submit(request, 0, kT0).status == QueueStatus::InvalidRequest);
        assert(loop.submit(request, 5, kT0).status == QueueStatus::InvalidRequest);
        assert(loop.queue().depth() == 0);
        // A duplicate live id is rejected too.
        assert(loop.submit(request, 2, kT0).status == QueueStatus::Ok);
        assert(loop.submit(request, 2, kT0).status == QueueStatus::InvalidRequest);
    }

    // Bounded queue overflow maps to the overload code (RT-SRV-008 surface).
    {
        ContinuousBatchLoop loop = make_loop(8, 4, 4, /*capacity=*/2);
        QueuedRequest a;
        a.request_id = 1;
        QueuedRequest b;
        b.request_id = 2;
        QueuedRequest c;
        c.request_id = 3;
        assert(loop.submit(a, 1, kT0).status == QueueStatus::Ok);
        assert(loop.submit(b, 1, kT0).status == QueueStatus::Ok);
        const QueueEnqueueResult full = loop.submit(c, 1, kT0);
        assert(full.status == QueueStatus::QueueFull);
        assert(full.error_code == "OKK-SRV-OVERLOADED");
        assert(loop.queue().depth() == 2);
    }

    // Nominal composition: FIFO arrivals admit in order, the KV slot id is
    // the request id, and completion returns the blocks to the pool.
    {
        ContinuousBatchLoop loop = make_loop(16, 4, 8);
        for (std::uint64_t id = 1; id <= 3; ++id) {
            QueuedRequest request;
            request.request_id = id;
            assert(loop.submit(request, 2, kT0).status == QueueStatus::Ok);
        }
        const auto plan = loop.compose_step(kT0);
        assert(plan.admitted.size() == 3);
        assert(plan.blocked_error_code.empty());
        for (std::size_t i = 0; i < plan.admitted.size(); ++i) {
            assert(plan.admitted[i].request_id == static_cast<std::uint64_t>(i + 1));
            assert(plan.admitted[i].slot_id == plan.admitted[i].request_id);
            assert(plan.admitted[i].kv_blocks == 2);
        }
        assert(loop.queue().depth() == 0);
        assert(loop.kv().free_blocks() == 10);
        check_invariants(loop);
        const auto done = loop.complete(2);
        assert(done.status == KvStatus::Ok && done.released == 2);
        assert(loop.kv().free_blocks() == 12);
        // Completing an unknown (or already completed) id changes nothing.
        const auto again = loop.complete(2);
        assert(again.status == KvStatus::UnknownSlot && again.released == 0);
        check_invariants(loop);
    }

    // Micro-batch cap: one step admits at most max_batch_size requests; the
    // rest stay queued in scheduler order.
    {
        ContinuousBatchLoop loop = make_loop(64, 4, 2);
        for (std::uint64_t id = 1; id <= 5; ++id) {
            QueuedRequest request;
            request.request_id = id;
            assert(loop.submit(request, 1, kT0).status == QueueStatus::Ok);
        }
        const auto first = loop.compose_step(kT0);
        assert(first.admitted.size() == 2);
        assert(first.blocked_error_code.empty());  // batch full is not a block
        assert(loop.queue().depth() == 3);
        const auto second = loop.compose_step(kT0);
        assert(second.admitted.size() == 2);
        assert(second.admitted[0].request_id == 3);
        assert(loop.queue().depth() == 1);
    }

    // Atomic-or-stay-queued: the head is admitted only when its whole
    // reservation is granted; on capacity exhaustion it keeps its queue
    // position (no re-enqueue aging reset) and no later request jumps ahead.
    {
        ContinuousBatchLoop loop = make_loop(4, 4, 8);
        QueuedRequest a;
        a.request_id = 1;
        QueuedRequest b;
        b.request_id = 2;
        QueuedRequest c;
        c.request_id = 3;  // would fit the 1 free block, but must not jump the queue
        assert(loop.submit(a, 3, kT0).status == QueueStatus::Ok);
        assert(loop.submit(b, 3, kT0).status == QueueStatus::Ok);
        assert(loop.submit(c, 1, kT0).status == QueueStatus::Ok);
        const auto plan = loop.compose_step(kT0);
        assert(plan.admitted.size() == 1 && plan.admitted[0].request_id == 1);
        assert(plan.blocked_error_code == "OKK-SRV-OVERLOADED");
        assert(loop.queue().depth() == 2);
        // A blocked head keeps its queue position and arrival record: the
        // failed attempt used peek/cancel semantics, not re-enqueue (a
        // re-enqueue would reset the aging clock and re-stamp arrival).
        const auto peek = loop.queue().peek_next(kT0);
        assert(peek.has_next && peek.request.request_id == 2);
        assert(peek.expired.empty());
        // Releasing the head's blocks unblocks the queue without re-composing.
        assert(loop.complete(1).status == KvStatus::Ok);
        const auto resumed = loop.compose_step(kT0);
        assert(resumed.admitted.size() == 2);
        assert(resumed.admitted[0].request_id == 2);
        assert(resumed.admitted[1].request_id == 3);
        assert(resumed.blocked_error_code.empty());
        check_invariants(loop);
    }

    // Priority classes order admission; aging promotion is visible to the
    // composition step through the shared peek-based selection.
    {
        ContinuousBatchLoop loop = make_loop(16, 4, 8);
        QueuedRequest low;
        low.request_id = 1;
        low.priority_class = 5;
        QueuedRequest high;
        high.request_id = 2;
        high.priority_class = 0;
        assert(loop.submit(low, 1, kT0).status == QueueStatus::Ok);
        assert(loop.submit(high, 1, kT0).status == QueueStatus::Ok);
        const auto plan = loop.compose_step(kT0);
        assert(plan.admitted.size() == 2);
        assert(plan.admitted[0].request_id == 2);  // highest class first
        assert(plan.admitted[1].request_id == 1);
    }

    // Wait-timeout sweep: expired waiters leave the queue before admission,
    // are reported once with the registry code, and nothing is admitted from
    // the expired set (RT-SRV-006).
    {
        ContinuousBatchLoop loop = make_loop(16, 4, 8);
        QueuedRequest stale;
        stale.request_id = 1;
        QueuedRequest fresh;
        fresh.request_id = 2;
        assert(loop.submit(stale, 1, kT0).status == QueueStatus::Ok);
        assert(loop.submit(fresh, 1, kT0 + 500).status == QueueStatus::Ok);
        // At kT0+1400 the stale waiter (waited 1400) has expired while the
        // fresh one (waited 900) has not.
        const auto plan = loop.compose_step(kT0 + 1400);
        assert(plan.timed_out.size() == 1 && plan.timed_out[0] == 1);
        assert(plan.timeout_error_code == "OKK-SRV-WAIT-TIMEOUT");
        assert(plan.admitted.size() == 1 && plan.admitted[0].request_id == 2);
        assert(loop.queue().depth() == 0);
        // The expired id left no reservation record behind: completing it is
        // an unknown slot, and a fresh submit of the same id is accepted.
        assert(loop.complete(1).status == KvStatus::UnknownSlot);
        assert(loop.submit(stale, 1, kT0 + 1400).status == QueueStatus::Ok);
    }

    // Peek is non-mutating: repeated peeks and failed composition leave the
    // queue depth and arrival order untouched.
    {
        // The first request takes the whole 2-block pool; the second blocks
        // on capacity and must survive repeated failed composition untouched.
        ContinuousBatchLoop loop = make_loop(2, 2, 8);
        QueuedRequest a;
        a.request_id = 1;
        QueuedRequest b;
        b.request_id = 2;
        assert(loop.submit(a, 2, kT0).status == QueueStatus::Ok);
        assert(loop.submit(b, 1, kT0).status == QueueStatus::Ok);
        const auto first = loop.compose_step(kT0);
        assert(first.admitted.size() == 1 && first.admitted[0].request_id == 1);
        for (int i = 0; i < 3; ++i) {
            const auto plan = loop.compose_step(kT0);
            assert(plan.admitted.empty());
            assert(plan.blocked_error_code == "OKK-SRV-OVERLOADED");
            assert(loop.queue().depth() == 1);
            const auto peek = loop.queue().peek_next(kT0);
            assert(peek.has_next && peek.request.request_id == 2);
            assert(peek.expired.empty());
        }
    }

    churn_run();

    return 0;
}