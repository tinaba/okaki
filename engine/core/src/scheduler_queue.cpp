#include "okaki/scheduler_queue.h"

#include <algorithm>
#include <limits>

namespace okaki::core {
namespace {

constexpr const char* kOverloadCode = "OKK-SRV-OVERLOADED";
constexpr const char* kTimeoutCode = "OKK-SRV-WAIT-TIMEOUT";

// Documented safe range (design §7.1: enforced at parse time; the
// constructor is the engine-side fail-closed backstop).
constexpr std::size_t kMinCapacity = 1;
constexpr std::size_t kMaxCapacity = 4096;
constexpr std::uint64_t kMinWaitTimeoutMs = 1000;
constexpr std::uint64_t kMaxWaitTimeoutMs = 300000;
constexpr std::uint64_t kMinAgingStepMs = 100;
constexpr std::uint64_t kMaxAgingStepMs = 60000;

}  // namespace

SchedulerQueue::SchedulerQueue(SchedulerQueueConfig config) : config_(config) {
    if (config_.capacity < kMinCapacity || config_.capacity > kMaxCapacity ||
        config_.wait_timeout_ms < kMinWaitTimeoutMs ||
        config_.wait_timeout_ms > kMaxWaitTimeoutMs || config_.aging_step_ms < kMinAgingStepMs ||
        config_.aging_step_ms > kMaxAgingStepMs) {
        return;  // fail closed: geometry unusable, no storage, every call rejects
    }
    entries_.reserve(config_.capacity);
}

bool SchedulerQueue::is_queued(std::uint64_t request_id) const noexcept {
    return std::any_of(entries_.begin(), entries_.end(),
                       [request_id](const Entry& e) { return e.request.request_id == request_id; });
}

QueueEnqueueResult SchedulerQueue::enqueue(QueuedRequest request, std::uint64_t now_ms) {
    QueueEnqueueResult result;
    if (config_.capacity < kMinCapacity || config_.capacity > kMaxCapacity ||
        config_.wait_timeout_ms < kMinWaitTimeoutMs ||
        config_.wait_timeout_ms > kMaxWaitTimeoutMs || config_.aging_step_ms < kMinAgingStepMs ||
        config_.aging_step_ms > kMaxAgingStepMs) {
        result.status = QueueStatus::InvalidConfig;
        return result;
    }
    if (request.priority_class > kMaxPriorityClass) {
        result.status = QueueStatus::InvalidRequest;
        return result;
    }
    if (is_queued(request.request_id)) {
        result.status = QueueStatus::InvalidRequest;
        return result;
    }
    if (entries_.size() >= config_.capacity) {
        result.status = QueueStatus::QueueFull;
        result.error_code = kOverloadCode;
        return result;
    }
    entries_.push_back(Entry{request, now_ms, next_arrival_});
    ++next_arrival_;
    result.status = QueueStatus::Ok;
    return result;
}

QueueStatus SchedulerQueue::cancel(std::uint64_t request_id) {
    auto entry = std::find_if(entries_.begin(), entries_.end(),
                              [request_id](const Entry& e) { return e.request.request_id == request_id; });
    if (entry == entries_.end()) {
        return QueueStatus::UnknownRequest;
    }
    entries_.erase(entry);
    return QueueStatus::Ok;
}

std::uint8_t SchedulerQueue::effective_class(const Entry& entry, std::uint64_t now_ms) const noexcept {
    const std::uint64_t waited_ms = now_ms >= entry.enqueued_ms ? now_ms - entry.enqueued_ms : 0;
    const std::uint64_t promotions = waited_ms / config_.aging_step_ms;
    const std::uint64_t class_num = entry.request.priority_class;
    return class_num > promotions ? static_cast<std::uint8_t>(class_num - promotions) : kTopPriorityClass;
}

QueueDequeueResult SchedulerQueue::dequeue_next(std::uint64_t now_ms) {
    QueueDequeueResult result;
    // Wait-timeout sweep first (RT-SRV-006): expired waiters leave the queue
    // before selection, so a stale waiter can never win a slot.
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                  [this, now_ms, &result](const Entry& e) {
                                      const std::uint64_t waited =
                                          now_ms >= e.enqueued_ms ? now_ms - e.enqueued_ms : 0;
                                      if (waited >= config_.wait_timeout_ms) {
                                          result.expired.push_back(e.request.request_id);
                                          return true;
                                      }
                                      return false;
                                  }),
                   entries_.end());
    if (!result.expired.empty()) {
        std::sort(result.expired.begin(), result.expired.end());
        result.timeout_error_code = kTimeoutCode;
    }
    if (entries_.empty()) {
        result.dequeued = false;
        return result;
    }
    auto best = entries_.begin();
    for (auto it = entries_.begin() + 1; it != entries_.end(); ++it) {
        const std::uint8_t best_class = effective_class(*best, now_ms);
        const std::uint8_t it_class = effective_class(*it, now_ms);
        if (it_class < best_class || (it_class == best_class && it->arrival_seq < best->arrival_seq)) {
            best = it;
        }
    }
    result.request = best->request;
    result.dequeued = true;
    entries_.erase(best);
    result.status = QueueStatus::Ok;
    return result;
}

QueuePeekResult SchedulerQueue::peek_next(std::uint64_t now_ms) const {
    QueuePeekResult result;
    if (config_.capacity < kMinCapacity || config_.capacity > kMaxCapacity ||
        config_.wait_timeout_ms < kMinWaitTimeoutMs ||
        config_.wait_timeout_ms > kMaxWaitTimeoutMs || config_.aging_step_ms < kMinAgingStepMs ||
        config_.aging_step_ms > kMaxAgingStepMs) {
        result.status = QueueStatus::InvalidConfig;
        return result;
    }
    // Expiry report mirrors the dequeue_next sweep condition exactly; the
    // queue itself is not modified (removal goes through cancel()).
    const auto is_expired = [this, now_ms](const Entry& e) {
        const std::uint64_t waited = now_ms >= e.enqueued_ms ? now_ms - e.enqueued_ms : 0;
        return waited >= config_.wait_timeout_ms;
    };
    std::vector<std::uint64_t> expired;
    for (const auto& e : entries_) {
        if (is_expired(e)) {
            expired.push_back(e.request.request_id);
        }
    }
    if (!expired.empty()) {
        std::sort(expired.begin(), expired.end());
        result.expired = std::move(expired);
        result.timeout_error_code = kTimeoutCode;
    }
    // Selection mirrors dequeue_next (expired waiters are swept out first,
    // so they never win a slot): lowest effective class, FIFO by arrival
    // within equal effective class.
    auto best = entries_.end();
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (is_expired(*it)) {
            continue;
        }
        if (best == entries_.end()) {
            best = it;
            continue;
        }
        const std::uint8_t best_class = effective_class(*best, now_ms);
        const std::uint8_t it_class = effective_class(*it, now_ms);
        if (it_class < best_class || (it_class == best_class && it->arrival_seq < best->arrival_seq)) {
            best = it;
        }
    }
    if (best == entries_.end()) {
        result.has_next = false;
        result.status = QueueStatus::Ok;
        return result;
    }
    result.request = best->request;
    result.has_next = true;
    result.status = QueueStatus::Ok;
    return result;
}

}  // namespace okaki::core