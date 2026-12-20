#include "okaki/overload.h"

#include <algorithm>
#include <limits>

namespace okaki::core {
namespace {

constexpr const char* kOverloadedCode = "OKK-SRV-OVERLOADED";

// Saturating multiply for the raw estimate; the product is clamped to the
// configured range right after, so saturation cannot produce a wrong small
// value and never wraps (fail closed on absurd inputs).
std::uint64_t saturating_mul(std::uint64_t a, std::uint64_t b) {
    const std::uint64_t max = std::numeric_limits<std::uint64_t>::max();
    if (a != 0 && b > max / a) {
        return max;
    }
    return a * b;
}

} // namespace

OverloadEstimator::OverloadEstimator(OverloadEstimatorConfig config) : config_(config) {}

LoadEstimate OverloadEstimator::estimate_queue_full(std::size_t queue_depth, std::uint64_t drain_interval_ms) const {
    LoadEstimate estimate;
    if (!config_.valid()) {
        // Fail closed: an inverted or zero range must not produce an estimate.
        estimate.status = OverloadStatus::InvalidConfig;
        return estimate;
    }
    // A queue that drained between observation and reporting admits the
    // request after all; never report overload for an empty queue.
    if (queue_depth == 0) {
        return estimate;
    }

    estimate.overloaded = true;
    estimate.error_code = kOverloadedCode;
    if (drain_interval_ms == 0) {
        // No drain-rate data: RT-SRV-008 allows omitting Retry-After.
        return estimate;
    }

    const std::uint64_t raw = saturating_mul(static_cast<std::uint64_t>(queue_depth), drain_interval_ms);
    estimate.retry_after_ms =
        std::clamp(raw, config_.min_retry_after_ms, config_.max_retry_after_ms);
    estimate.estimate_available = true;
    return estimate;
}

} // namespace okaki::core