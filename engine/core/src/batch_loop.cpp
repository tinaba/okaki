#include "okaki/batch_loop.h"

namespace okaki::core {
namespace {

// Documented batch geometry bounds; a loop that cannot compose at least one
// request fails closed (RT-SRV-003).
constexpr std::size_t kMinBatchSize = 1;
constexpr std::size_t kMaxBatchSize = 256;

}  // namespace

ContinuousBatchLoop::ContinuousBatchLoop(SchedulerQueueConfig queue_config,
                                         KvBlockManagerConfig kv_config,
                                         BatchLoopConfig loop_config)
    : loop_config_(loop_config), queue_(queue_config), kv_pool_(kv_config) {
    if (loop_config_.max_batch_size < kMinBatchSize || loop_config_.max_batch_size > kMaxBatchSize) {
        return;  // fail closed: unusable geometry, submits reject, steps are empty
    }
    config_valid_ = true;
    pending_blocks_.reserve(queue_config.capacity);
}

std::size_t ContinuousBatchLoop::blocks_of(std::uint64_t request_id) const noexcept {
    for (const auto& entry : pending_blocks_) {
        if (entry.first == request_id) {
            return entry.second;
        }
    }
    return 0;  // ids with a pending record always need >= 1 block
}

QueueEnqueueResult ContinuousBatchLoop::submit(const QueuedRequest& request,
                                               std::size_t kv_blocks, std::uint64_t now_ms) {
    QueueEnqueueResult result;
    if (!config_valid_) {
        result.status = QueueStatus::InvalidConfig;
        return result;
    }
    // A request that could never be satisfied atomically (blocks outside
    // [1, per-slot bound]) would stall the strict-order head forever, so it
    // fails closed here instead of dead-locking the queue.
    if (kv_blocks < 1 || kv_blocks > kv_pool_.config().max_blocks_per_slot) {
        result.status = QueueStatus::InvalidRequest;
        return result;
    }
    // A second live reservation record for one id would corrupt admission;
    // the queue also rejects duplicates, so this only catches ids whose
    // queued copy was removed through another path.
    if (blocks_of(request.request_id) != 0) {
        result.status = QueueStatus::InvalidRequest;
        return result;
    }
    result = queue_.enqueue(request, now_ms);
    if (result.status == QueueStatus::Ok) {
        pending_blocks_.emplace_back(request.request_id, kv_blocks);
    }
    return result;
}

BatchStepPlan ContinuousBatchLoop::compose_step(std::uint64_t now_ms) {
    BatchStepPlan plan;
    if (!config_valid_) {
        return plan;  // fail closed: nothing is composed from an invalid loop
    }
    // Wait-timeout sweep first (RT-SRV-006): expired waiters leave the queue
    // before admission, mirroring dequeue_next's ordering guarantee.
    const QueuePeekResult peek = queue_.peek_next(now_ms);
    if (peek.status != QueueStatus::Ok) {
        return plan;
    }
    for (const std::uint64_t id : peek.expired) {
        queue_.cancel(id);
        for (auto it = pending_blocks_.begin(); it != pending_blocks_.end(); ++it) {
            if (it->first == id) {
                pending_blocks_.erase(it);
                break;
            }
        }
        plan.timed_out.push_back(id);
    }
    if (!plan.timed_out.empty()) {
        plan.timeout_error_code = peek.timeout_error_code;
    }
    // Strict-order micro-batch composition (design §7.1/§7.2): admit heads
    // in scheduler order while batch room remains; the first reservation
    // that cannot be granted atomically stops composition and the request
    // keeps its queue position (atomic or stay queued - RT-SRV-003).
    while (plan.admitted.size() < loop_config_.max_batch_size) {
        const QueuePeekResult next = queue_.peek_next(now_ms);
        if (!next.has_next) {
            break;
        }
        const std::size_t blocks = blocks_of(next.request.request_id);
        const KvReserveResult reserved = kv_pool_.reserve_slot(next.request.request_id, blocks);
        if (reserved.status == KvStatus::Ok) {
            queue_.cancel(next.request.request_id);
            for (auto it = pending_blocks_.begin(); it != pending_blocks_.end(); ++it) {
                if (it->first == next.request.request_id) {
                    pending_blocks_.erase(it);
                    break;
                }
            }
            plan.admitted.push_back(
                BatchAdmission{next.request.request_id, next.request.request_id, blocks});
            continue;
        }
        // Capacity exhaustion (OKK-SRV-OVERLOADED) or a latched ownership
        // failure both surface here; the control plane maps the code onto
        // the overload path (RT-SRV-008, PR-050).
        plan.blocked_error_code = reserved.error_code;
        break;
    }
    return plan;
}

KvReleaseResult ContinuousBatchLoop::complete(std::uint64_t request_id) {
    // The KV slot id is the request id; the manager's ownership audit runs
    // on release (design §10.3), and an id that is not an active slot is
    // rejected with UnknownSlot without changing pool state.
    return kv_pool_.release_slot(request_id);
}

}  // namespace okaki::core