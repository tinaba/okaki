// Softmax kernel (PR-037 "Kernels II", design §4.1; RT-OP-003 coverage
// "softmax"). Portable scalar reference implementation whose semantics the
// CUDA bodies must match.
//
// Numerically stable: the row maximum is subtracted before exponentiation,
// so extreme inputs (e.g. all 1000.0) still produce a valid distribution.
#pragma once

#include <cstddef>

#include "okaki/kernels/status.h"

namespace okaki::kernels {

/// out[i] = exp(in[i] - max) / sum(exp(in - max)).
/// Precondition: `count` >= 1 and every input is finite; violations fail
/// closed with kInvalidArgument and leave `out` untouched.
KernelStatus softmax(const float* in, float* out, std::size_t count);

}  // namespace okaki::kernels