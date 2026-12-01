// Handshake boundary policy (design §5.3, PB-09): the engine and the control
// plane exchange protocol major/minor plus capability bitmaps; any violation
// fails closed with OKK-CPV-0001. Pure logic so it is unit-testable without
// a gRPC transport.
#pragma once

#include <cstdint>
#include <string>

namespace okaki::core {

// Protocol the engine was built against. Minor bumps are additive; the engine
// accepts a control plane at or below its minor but never above its major.
constexpr std::uint32_t kProtoMajor = 1;
constexpr std::uint32_t kProtoMinor = 0;

// Capability bits both sides must agree on. Bit 0 covers the M2 surface
// (Lifecycle.Handshake + Diagnostics.Health/Snapshot).
constexpr std::uint64_t kRequiredCapabilities = 1ULL;

struct HandshakePolicyResult {
    bool accepted = false;
    // Empty when accepted; otherwise the registry code plus one clause of
    // explanation, copied verbatim into HandshakeResponse.rejection_reason.
    std::string rejection_reason;
};

// Evaluates a client's (control-plane) handshake declaration against the
// engine's protocol constants. Rejects: unknown major, minor above the
// engine's, or a missing required capability bit.
HandshakePolicyResult evaluate_handshake(std::uint32_t client_major,
                                         std::uint32_t client_minor,
                                         std::uint64_t client_capabilities);

}  // namespace okaki::core
