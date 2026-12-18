// Normalization kernels (PR-037 "Kernels II", design §4.1; RT-OP-003
// coverage "RMSNorm or LayerNorm"). Portable scalar reference
// implementations whose semantics the CUDA bodies must match.
//
// All reductions run over float32; inputs and weights are caller-owned with
// a caller-guaranteed length of `dim` floats. Non-finite inputs and null
// pointers fail closed with kInvalidArgument and leave `out` untouched.
#pragma once

#include <cstddef>

#include "okaki/kernels/status.h"

namespace okaki::kernels {

/// Root-mean-square layer normalization:
///   out[i] = (x[i] / sqrt(mean(x^2) + eps)) * weight[i]
/// `eps` must be non-negative; `weight` has length `dim`.
KernelStatus rmsnorm(const float* x, const float* weight, float eps,
                     float* out, std::size_t dim);

/// Layer normalization:
///   mean = sum(x) / dim
///   var  = sum((x[i] - mean)^2) / dim
///   out[i] = ((x[i] - mean) / sqrt(var + eps)) * gamma[i] + beta[i]
/// `eps` must be non-negative; `gamma` and `beta` have length `dim`.
KernelStatus layernorm(const float* x, const float* gamma, const float* beta,
                       float eps, float* out, std::size_t dim);

}  // namespace okaki::kernels