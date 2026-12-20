#include "okaki/cancellation.h"

namespace okaki::core {
namespace {

// Documented budget range (design §7.1: 2 s default; the constructor is the
// engine-side fail-closed backstop).
constexpr std::uint64_t kMinBudgetMs = 1;
constexpr std::uint64_t kMaxBudgetMs = 60000;

}  // namespace

CancellationCoordinator::CancellationCoordinator(CancellationDeps deps, CancellationConfig config)
    : deps_(deps), config_(config) {}

bool CancellationCoordinator::config_usable_() const noexcept {
    return deps_.queue != nullptr && deps_.kv != nullptr &&
           config_.reclaim_budget_ms >= kMinBudgetMs && config_.reclaim_budget_ms <= kMaxBudgetMs;
}

CancelReport CancellationCoordinator::cancel_request(std::uint64_t request_id, std::uint64_t slot_id,
                                                     std::uint64_t start_ms, std::uint64_t now_ms) {
    CancelReport report;
    if (!config_usable_()) {
        report.status = CancelStatus::InvalidConfig;
        return report;
    }

    const std::uint64_t elapsed = now_ms >= start_ms ? now_ms - start_ms : 0;
    report.reclaim_elapsed_ms = elapsed;
    report.within_budget = elapsed <= config_.reclaim_budget_ms;

    // Queue side (RT-SRV-009 queue removal): absent-from-queue is not an
    // error by itself - the request may already hold KV or be active in a
    // batch - so only record what happened.
    const QueueStatus queue_status = deps_.queue->cancel(request_id);
    report.removed_from_queue = queue_status == QueueStatus::Ok;

    // KV side (RT-SRV-009 reclaim): release the slot when one was assigned.
    bool known = report.removed_from_queue;
    if (slot_id != 0) {
        const KvReleaseResult release = deps_.kv->release_slot(slot_id);
        if (release.status != KvStatus::Ok) {
            // Fail closed: surface the refusal (ownership audit latches the
            // manager itself); never report a cancel as complete here.
            report.status = CancelStatus::ReclaimFailed;
            report.error_code = release.error_code;
            return report;
        }
        report.kv_released = release.released > 0;
        report.blocks_reclaimed = release.released;
        known = true;
    }

    if (!known) {
        // Neither queued nor slot-holding: a double-cancel or an id that was
        // never known. Visible, not silent (RT-API-007 propagation contract).
        report.status = CancelStatus::UnknownRequest;
        return report;
    }
    if (!report.within_budget) {
        // The removals are synchronous, so this fires only when the caller's
        // clock shows the reclaim already consumed the budget (e.g. a
        // queued cancel that waited past the deadline before close).
        report.status = CancelStatus::OverBudget;
        return report;
    }
    report.status = CancelStatus::Ok;
    return report;
}

}  // namespace okaki::core