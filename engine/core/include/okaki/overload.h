// Overload detection and load estimation for the bounded request queue
// (RT-SRV-008, RT-SRV-012; design §5.1, §7.1). When the bounded queue cannot
// admit a request, the engine surfaces an overload decision with an optional
// load estimate; the control plane converts it into the 429 + Retry-After
// response (design line "control plane receives a load estimate").
//
// The estimator is deterministic and clock-free: the caller supplies the
// observed drain interval (average milliseconds between admitted requests).
// When no drain data is available the estimate is marked unavailable and the
// control plane omits Retry-After (RT-SRV-008: "where an estimate is
// available").

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace okaki::core {

/// Result status of an overload evaluation.
enum class OverloadStatus : std::uint8_t {
    Ok,            ///< Evaluation completed.
    InvalidConfig, ///< Fail closed: estimator configured with an empty or inverted range.
};

/// Configuration for the overload estimator (design §7.1).
struct OverloadEstimatorConfig {
    /// Lower clamp for a computed Retry-After estimate. Must be >= 1.
    std::uint64_t min_retry_after_ms = 100;
    /// Upper clamp for a computed Retry-After estimate. The default matches
    /// the scheduler queue wait timeout: an estimate never exceeds the
    /// documented maximum wait (design §7.1).
    std::uint64_t max_retry_after_ms = 30000;

    bool valid() const { return min_retry_after_ms >= 1 && min_retry_after_ms <= max_retry_after_ms; }
};

/// Outcome of an overload evaluation (RT-SRV-008).
struct LoadEstimate {
    OverloadStatus status = OverloadStatus::Ok;
    /// True when the queue cannot admit the request (queue full).
    bool overloaded = false;
    /// True when a bounded Retry-After estimate could be computed. When
    /// false the control plane must omit the Retry-After header.
    bool estimate_available = false;
    /// Clamped Retry-After estimate in milliseconds (valid when
    /// estimate_available).
    std::uint64_t retry_after_ms = 0;
    /// Stable registry code carried to the control plane on overload
    /// ("OKK-SRV-OVERLOADED"); empty otherwise.
    std::string error_code;
};

/// Computes overload decisions and Retry-After load estimates for the
/// bounded request queue. Stateless; safe for concurrent const use.
class OverloadEstimator {
public:
    explicit OverloadEstimator(OverloadEstimatorConfig config);

    const OverloadEstimatorConfig& config() const noexcept { return config_; }

    /// Evaluates the bounded-queue-full path.
    ///
    /// @param queue_depth Number of requests currently queued (the caller's
    ///        observation; a queue that drained since the observation is
    ///        reported as not overloaded).
    /// @param drain_interval_ms Observed average milliseconds between
    ///        admitted requests; 0 means "no drain data" and suppresses the
    ///        estimate (estimate_available = false).
    LoadEstimate estimate_queue_full(std::size_t queue_depth, std::uint64_t drain_interval_ms) const;

private:
    OverloadEstimatorConfig config_;
};

} // namespace okaki::core