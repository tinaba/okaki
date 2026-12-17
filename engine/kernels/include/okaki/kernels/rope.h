// Rotary position embedding kernel (PR-037 "Kernels II", design §4.1;
// RT-OP-003 coverage "RoPE"). Portable scalar reference implementation
// whose semantics the CUDA bodies must match.
//
// Half-split (GPT-NeoX / llama.cpp style) rotation over one attention head
// vector: with half = head_dim / 2 and angle_i = position /
// theta_base^(2i / head_dim) for i in [0, half),
//
//   out[i]      = in[i]      * cos(angle_i) - in[i + half] * sin(angle_i)
//   out[i+half] = in[i + half] * cos(angle_i) + in[i]      * sin(angle_i)
//
// The rotation preserves the vector norm. `out` may alias `in` (each pair
// is computed before it is written).
#pragma once

#include <cstddef>

#include "okaki/kernels/status.h"

namespace okaki::kernels {

/// Applies rotary embeddings for one head vector at `position`.
/// Precondition: `head_dim` is even and >= 2, `position` >= 0,
/// `theta_base` is finite and > 1.0 (the de-facto standard is 10000.0),
/// and both buffers hold `head_dim` finite floats. Violations fail closed
/// with kInvalidArgument and leave `out` untouched.
KernelStatus rope_apply(const float* in, float* out, std::size_t head_dim,
                        long long position, float theta_base);

}  // namespace okaki::kernels