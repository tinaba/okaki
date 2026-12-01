#include "okaki/engine_state.h"

namespace okaki::engine {

void EngineRuntimeState::settle(const core::CompatDecision& decision) {
    std::lock_guard<std::mutex> lock(mutex_);
    decision_text_ = decision.text;
    entry_id_ = decision.entry_id;
    state_ = decision.outcome == core::CompatOutcome::Certified ? RuntimeState::Ready
                                                                : RuntimeState::CompatFailClosed;
}

RuntimeState EngineRuntimeState::state() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

std::string EngineRuntimeState::decision_text() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return decision_text_;
}

std::string EngineRuntimeState::entry_id() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entry_id_;
}

}  // namespace okaki::engine
