// Overload detection and load-estimation tests (RT-SRV-008, RT-SRV-012).
#include "okaki/overload.h"

#include "okaki/testing/assert_liveness.h"

#include <cassert>
#include <limits>

using namespace okaki;
using okaki::core::LoadEstimate;
using okaki::core::OverloadEstimator;
using okaki::core::OverloadEstimatorConfig;
using okaki::core::OverloadStatus;

static OverloadEstimator make_default() {
    return OverloadEstimator(OverloadEstimatorConfig{});
}

static void empty_range_fails_closed() {
    // An inverted range must not produce an estimate (fail closed).
    OverloadEstimator estimator(OverloadEstimatorConfig{.min_retry_after_ms = 500, .max_retry_after_ms = 100});
    const LoadEstimate estimate = estimator.estimate_queue_full(128, 25);
    assert(estimate.status == OverloadStatus::InvalidConfig);
    assert(!estimate.overloaded);
    assert(!estimate.estimate_available);

    // A zero lower bound is also invalid.
    OverloadEstimator zero_min(OverloadEstimatorConfig{.min_retry_after_ms = 0, .max_retry_after_ms = 100});
    const LoadEstimate invalid = zero_min.estimate_queue_full(128, 25);
    assert(invalid.status == OverloadStatus::InvalidConfig);
}

static void empty_queue_is_not_overloaded() {
    // A queue that drained since the observation admits the request.
    const OverloadEstimator estimator = make_default();
    const LoadEstimate estimate = estimator.estimate_queue_full(0, 25);
    assert(estimate.status == OverloadStatus::Ok);
    assert(!estimate.overloaded);
    assert(!estimate.estimate_available);
    assert(estimate.error_code.empty());
}

static void full_queue_without_drain_data_omits_estimate() {
    // RT-SRV-008: Retry-After only "where an estimate is available".
    const OverloadEstimator estimator = make_default();
    const LoadEstimate estimate = estimator.estimate_queue_full(128, 0);
    assert(estimate.status == OverloadStatus::Ok);
    assert(estimate.overloaded);
    assert(!estimate.estimate_available);
    assert(estimate.error_code == "OKK-SRV-OVERLOADED");
}

static void estimate_is_depth_times_drain_clamped() {
    OverloadEstimatorConfig config{.min_retry_after_ms = 100, .max_retry_after_ms = 30000};
    const OverloadEstimator estimator(config);

    // 40 queued * 25ms = 1000ms.
    const LoadEstimate mid = estimator.estimate_queue_full(40, 25);
    assert(mid.overloaded);
    assert(mid.estimate_available);
    assert(mid.retry_after_ms == 1000);

    // Clamped up to the minimum.
    const LoadEstimate small = estimator.estimate_queue_full(1, 1);
    assert(small.retry_after_ms == 100);

    // Clamped down to the maximum.
    const LoadEstimate large = estimator.estimate_queue_full(128, 30000);
    assert(large.retry_after_ms == 30000);
}

static void absurd_inputs_saturate_without_overflow() {
    const OverloadEstimator estimator = make_default();
    // Saturating arithmetic: the result stays within the configured range
    // and never wraps around to a small value.
    const LoadEstimate huge =
        estimator.estimate_queue_full(std::numeric_limits<std::size_t>::max(), std::numeric_limits<std::uint64_t>::max());
    assert(huge.overloaded);
    assert(huge.estimate_available);
    assert(huge.retry_after_ms == estimator.config().max_retry_after_ms);
}

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }
    empty_range_fails_closed();
    empty_queue_is_not_overloaded();
    full_queue_without_drain_data_omits_estimate();
    estimate_is_depth_times_drain_clamped();
    absurd_inputs_saturate_without_overflow();
    return 0;
}