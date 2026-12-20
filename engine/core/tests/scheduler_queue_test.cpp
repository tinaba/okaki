// Scheduler queue tests (PR-045, RT-SRV-004..007, AC-010): bounded rejection,
// FIFO within class, aging-based starvation prevention, wait-timeout sweep,
// and cancellation removal.
#include <string>
#include <vector>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/scheduler_queue.h"

using okaki::core::kMaxPriorityClass;
using okaki::core::kTopPriorityClass;
using okaki::core::QueuedRequest;
using okaki::core::QueueStatus;
using okaki::core::SchedulerQueue;
using okaki::core::SchedulerQueueConfig;

namespace {

SchedulerQueueConfig make_config(std::size_t capacity = 128) {
    SchedulerQueueConfig config;
    config.capacity = capacity;
    return config;
}

QueuedRequest make_request(std::uint64_t id, std::uint8_t priority_class = kTopPriorityClass) {
    return QueuedRequest{id, priority_class};
}

}  // namespace

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }

    // Bounded queue: the excess request is rejected with the overload code
    // and the queue is unchanged (RT-SRV-004/005, RT-SRV-008 signal).
    {
        SchedulerQueue queue(make_config(2));
        assert(queue.capacity() == 2);
        assert(queue.enqueue(make_request(1), 0).status == QueueStatus::Ok);
        assert(queue.enqueue(make_request(2), 0).status == QueueStatus::Ok);
        auto full = queue.enqueue(make_request(3), 0);
        assert(full.status == QueueStatus::QueueFull);
        assert(full.error_code == "OKK-SRV-OVERLOADED");
        assert(queue.depth() == 2);
    }

    // Default geometry matches the documented defaults (RT-SRV-005/006).
    {
        SchedulerQueueConfig defaults;
        assert(defaults.capacity == 128);
        assert(defaults.wait_timeout_ms == 30000);
    }

    // FIFO within a priority class: arrival order is the dequeue order.
    {
        SchedulerQueue queue(make_config());
        assert(queue.enqueue(make_request(10), 0).status == QueueStatus::Ok);
        assert(queue.enqueue(make_request(11), 0).status == QueueStatus::Ok);
        assert(queue.enqueue(make_request(12), 0).status == QueueStatus::Ok);
        assert(queue.dequeue_next(0).request.request_id == 10);
        assert(queue.dequeue_next(0).request.request_id == 11);
        assert(queue.dequeue_next(0).request.request_id == 12);
        auto empty = queue.dequeue_next(0);
        assert(!empty.dequeued && empty.expired.empty());
    }

    // Higher class wins while its effective class is lower.
    {
        SchedulerQueue queue(make_config());
        assert(queue.enqueue(make_request(1, 5), 0).status == QueueStatus::Ok);
        assert(queue.enqueue(make_request(2, 1), 0).status == QueueStatus::Ok);
        assert(queue.dequeue_next(0).request.request_id == 2);
        assert(queue.dequeue_next(0).request.request_id == 1);
    }

    // Starvation prevention (AC-010, RT-SRV-007): a low-priority waiter is
    // promoted one class per aging step, so sustained high-priority arrivals
    // cannot starve it before the wait timeout.
    {
        SchedulerQueueConfig config = make_config();
        config.aging_step_ms = 100;
        config.wait_timeout_ms = 30000;
        SchedulerQueue queue(config);
        assert(queue.enqueue(make_request(100, 3), 0).status == QueueStatus::Ok);
        // A burst of top-class arrivals at every step.
        for (std::uint64_t t = 0; t <= 500; t += 100) {
            assert(queue.enqueue(make_request(1000 + t, 0), t).status == QueueStatus::Ok);
        }
        // At t=0 the oldest arrival is class 3 and loses to class 0.
        assert(queue.dequeue_next(0).request.request_id == 1000);
        // By t=300 the waiter has been promoted 3 classes -> effective 0,
        // FIFO inside the class puts it ahead of the t=100 arrival.
        auto res = queue.dequeue_next(300);
        assert(res.dequeued && res.request.request_id == 100);
    }

    // Wait-timeout sweep (RT-SRV-006): a waiter at exactly the timeout is
    // expired, removed, and reported with the structured code.
    {
        SchedulerQueueConfig config = make_config();
        SchedulerQueue queue(config);
        assert(queue.enqueue(make_request(7), 0).status == QueueStatus::Ok);
        assert(queue.enqueue(make_request(8), 0).status == QueueStatus::Ok);
        auto res = queue.dequeue_next(29999);
        assert(res.expired.empty() && res.timeout_error_code.empty());
        assert(res.dequeued && res.request.request_id == 7);  // FIFO, not expired
        // One ms short of the timeout, id 8 is still selectable.
        assert(queue.dequeue_next(29999).request.request_id == 8);
        assert(queue.enqueue(make_request(9), 0).status == QueueStatus::Ok);
        // At exactly the timeout every remaining waiter expires with it.
        auto sweep = queue.dequeue_next(30000);
        assert(!sweep.dequeued);
        assert(sweep.expired.size() == 1 && sweep.expired[0] == 9);
        assert(sweep.timeout_error_code == "OKK-SRV-WAIT-TIMEOUT");
        assert(queue.depth() == 0);
    }

    // Cancellation removes from the queue (RT-SRV-009 queue side).
    {
        SchedulerQueue queue(make_config());
        assert(queue.enqueue(make_request(5), 0).status == QueueStatus::Ok);
        assert(queue.cancel(5) == QueueStatus::Ok);
        assert(queue.cancel(5) == QueueStatus::UnknownRequest);
        assert(queue.depth() == 0);
        // A cancelled id can be re-queued (id reuse after removal).
        assert(queue.enqueue(make_request(5), 1).status == QueueStatus::Ok);
        assert(queue.is_queued(5));
    }

    // Invalid requests and geometry fail closed.
    {
        SchedulerQueue queue(make_config());
        assert(queue.enqueue(make_request(1, kMaxPriorityClass + 1), 0).status ==
               QueueStatus::InvalidRequest);
        assert(queue.enqueue(make_request(1), 0).status == QueueStatus::Ok);
        assert(queue.enqueue(make_request(1), 0).status == QueueStatus::InvalidRequest);
        assert(queue.depth() == 1);

        SchedulerQueueConfig zero_capacity = make_config(0);
        SchedulerQueue invalid(zero_capacity);
        assert(invalid.enqueue(make_request(1), 0).status == QueueStatus::InvalidConfig);

        SchedulerQueueConfig huge_capacity = make_config(4097);
        SchedulerQueue too_big(huge_capacity);
        assert(too_big.enqueue(make_request(1), 0).status == QueueStatus::InvalidConfig);

        SchedulerQueueConfig slow_timeout = make_config();
        slow_timeout.wait_timeout_ms = 999;
        SchedulerQueue impatient(slow_timeout);
        assert(impatient.enqueue(make_request(1), 0).status == QueueStatus::InvalidConfig);
    }

    // Peek (PR-046 support): reports the dequeue selection and expiry set
    // without mutating the queue; expired waiters are reported but never
    // selected, so the batching loop can reserve KV before committing.
    {
        SchedulerQueue queue(make_config());
        assert(queue.peek_next(0).status == QueueStatus::Ok);
        assert(!queue.peek_next(0).has_next);
        assert(queue.enqueue(make_request(5), 0).status == QueueStatus::Ok);
        assert(queue.enqueue(make_request(9), 100).status == QueueStatus::Ok);
        const auto peek = queue.peek_next(200);
        assert(peek.status == QueueStatus::Ok);
        assert(peek.has_next && peek.request.request_id == 5);  // FIFO head
        assert(peek.expired.empty());
        assert(queue.depth() == 2);  // peek changed nothing
        // Repeated peeks are stable and match dequeue_next's selection.
        assert(queue.peek_next(200).request.request_id == 5);
        assert(queue.dequeue_next(200).request.request_id == 5);

    }
    {
        // At the timeout boundary the stale waiter is reported expired and
        // excluded from the selection; the queue itself is untouched.
        SchedulerQueueConfig config = make_config();
        config.wait_timeout_ms = 1000;
        SchedulerQueue queue(config);
        assert(queue.enqueue(make_request(1), 0).status == QueueStatus::Ok);
        assert(queue.enqueue(make_request(2), 600).status == QueueStatus::Ok);
        // At t=1500 the first waiter (waited 1500) has expired while the
        // second (waited 900) has not.
        const auto peek = queue.peek_next(1500);
        assert(peek.expired.size() == 1 && peek.expired[0] == 1);
        assert(peek.timeout_error_code == "OKK-SRV-WAIT-TIMEOUT");
        assert(peek.has_next && peek.request.request_id == 2);  // expired not selected
        assert(queue.depth() == 2);  // removal is cancel()'s job
        assert(queue.cancel(1) == QueueStatus::Ok);
        assert(queue.peek_next(1500).expired.empty());
    }
    {
        SchedulerQueueConfig zero_capacity = make_config(0);
        SchedulerQueue invalid(zero_capacity);
        assert(invalid.peek_next(0).status == QueueStatus::InvalidConfig);
    }

    return 0;
}