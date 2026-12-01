// Backend adapter seam: the single boundary through which Runtime Core may
// touch vendor GPU APIs (design §4.2, ARC-003). Kernels, allocations, streams,
// and error translation are implemented behind this interface in M5.
#pragma once

#include <string_view>

namespace okaki::backend::cuda {

inline constexpr std::string_view kBackendName = "cuda";

/// The adapter descriptor exposed through the seam (diagnostics/matrix rows).
constexpr std::string_view backend_name() { return kBackendName; }

}  // namespace okaki::backend::cuda
