// Minimal identity surface for the runtime core (design §2.1, TF-01).
// Full build/protocol identity reporting arrives with the Handshake RPC (M2).
#pragma once

#include <string_view>

namespace okaki::core {

inline constexpr std::string_view kEngineName = "okaki-engine";

/// Engine build version, from the CMake project version.
constexpr std::string_view kVersion = OKAKI_ENGINE_VERSION;

}  // namespace okaki::core
