// State machine settle semantics (PR-019): CompatFailClosed vs Ready must be
// driven purely by the compat decision; the gRPC layer maps these onto the
// proto enum, so correctness here gates every downstream surface.
#ifndef NDEBUG
#undef NDEBUG  // test asserts must fire in Release (CI uses Release-only ports)
#endif
#include <cassert>
#include <iostream>
#include <string>

#include "okaki/engine_state.h"

using okaki::core::CompatDecision;
using okaki::core::CompatOutcome;
using okaki::engine::EngineRuntimeState;
using okaki::engine::RuntimeState;

int main() {
    EngineRuntimeState starting;
    assert(starting.state() == RuntimeState::Starting);
    assert(starting.decision_text().empty());
    assert(starting.entry_id().empty());

    EngineRuntimeState fail;
    fail.settle(CompatDecision{CompatOutcome::FailClosed,
                               "compat fail closed: driver spoofing detected",
                               {}});
    assert(fail.state() == RuntimeState::CompatFailClosed);
    assert(fail.decision_text() == "compat fail closed: driver spoofing detected");
    // Entry id only meaningful for certified outcomes.
    // entry_id mirrors the decision; fail-closed decisions carry none.
    assert(fail.entry_id().empty());

    EngineRuntimeState ready;
    ready.settle(CompatDecision{CompatOutcome::Certified,
                                "certified against matrix entry 'rtx5090-windows-certified'",
                                "rtx5090-windows-certified"});
    assert(ready.state() == RuntimeState::Ready);
    assert(ready.entry_id() == "rtx5090-windows-certified");

    std::cout << "engine_state_test OK\n";
    return 0;
}
