// Elementwise float32 kernels (PR-036 "Kernels I", design §4.1; RT-OP-003
// coverage "elementwise"). Portable scalar reference implementations whose
// semantics the CUDA bodies must match. Activation functions (silu/gelu
// family) are a separate matrix row and land with "Kernels II" (PR-037).
//
// Buffers are caller-owned with a caller-guaranteed length of `count`
// floats; null pointers fail closed.
#pragma once

#include <cstddef>

#include "okaki/kernels/status.h"

namespace okaki::kernels {

/// out[i] = lhs[i] + rhs[i].
KernelStatus elementwise_add(const float* lhs, const float* rhs, float* out,
                             std::size_t count);

/// out[i] = lhs[i] * rhs[i].
KernelStatus elementwise_mul(const float* lhs, const float* rhs, float* out,
                             std::size_t count);

/// out[i] = lhs[i] * factor (shared primitive for scalar multiplication).
KernelStatus elementwise_scale(const float* lhs, float factor, float* out,
                               std::size_t count);

}  // namespace okaki::kernels