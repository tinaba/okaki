// CUDA backend adapter (design §4.2, ARC-003): the only place where vendor
// CUDA types may appear. Implements the vendor-neutral seam
// (`okaki/backend/seam.h`); the real cuBLASLt/device path lands in PR-035
// behind `OKAKI_CUDA_BACKEND_ENABLED` (set by CMake when the CUDA toolkit is
// found). Without the toolkit the adapter still builds everywhere and fails
// closed with SeamError::kUnsupported.
#pragma once

#include <memory>
#include <string_view>

#include "okaki/backend/seam.h"

namespace okaki::backend::cuda {

inline constexpr std::string_view kBackendName = "cuda";

/// The adapter descriptor exposed through the seam (diagnostics/matrix rows).
constexpr std::string_view backend_name() { return kBackendName; }

/// True when this binary was built against a CUDA toolkit and can serve real
/// device work. The stub build always answers false; callers must treat
/// false as "do not attempt model execution" (fail closed).
bool cuda_backend_toolkit_available() noexcept;

/// Build the CUDA adapter instance. Never null: when the toolkit is absent
/// the returned backend reports kUnsupported for every operation.
std::unique_ptr<IBackend> create_cuda_backend() noexcept;

/// Translate a `cudaError_t` value (numeric, so no vendor header leaks into
/// the seam or its callers) into the neutral SeamError class. Values follow
/// the stable CUDA runtime error ABI; the table is cross-checked with
/// static_asserts against the real enum in toolkit-enabled builds.
SeamError translate_cuda_status(int cuda_status) noexcept;

}  // namespace okaki::backend::cuda