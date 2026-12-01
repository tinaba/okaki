// Engine runtime state machine (PR-016/PR-019): tracks the compatibility
// outcome and gates work surfaces. Pure logic (no gRPC) so it is unit-
// testable; the gRPC service layer maps RuntimeState onto the proto
// EngineState enum.
#pragma once

#include <mutex>
#include <string>

#include "okaki/compat_eval.h"

namespace okaki::engine {

enum class RuntimeState : std::uint8_t {
    Starting,
    CompatFailClosed,
    Ready,
};

class EngineRuntimeState {
  public:
    // Initial state is Starting; call exactly once after the compatibility
    // evaluation (design §2.3 step 4).
    void settle(const core::CompatDecision& decision);

    RuntimeState state() const;
    // compat_decision text for EngineHealth (RT-COMP-004).
    std::string decision_text() const;
    std::string entry_id() const;

  private:
    mutable std::mutex mutex_;
    RuntimeState state_ = RuntimeState::Starting;
    std::string decision_text_;
    std::string entry_id_;
};

}  // namespace okaki::engine
