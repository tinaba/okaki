// Q4_K dequantization kernel (PR-036 "Kernels I", RT-OP-003 coverage
// "dequantization"; block layout record in quant.h).
//
// Portable scalar reference implementation (design §4.1): it is the
// numerical oracle the CUDA kernel bodies and the numerical harness
// (RT-OP-007) are validated against.
#pragma once

#include <cstddef>

#include "okaki/kernels/quant.h"
#include "okaki/kernels/status.h"

namespace okaki::kernels {

/// Dequantizes `block_count` contiguous Q4_K blocks (kQ4KBlockBytes each)
/// into `block_count * kQ4KElementsPerBlock` float32 weights, in block and
/// element order. Fails closed (kInvalidArgument) on null pointers without
/// writing anything.
KernelStatus dequantize_q4_k(const void* blocks, std::size_t block_count,
                             float* out_weights);

}  // namespace okaki::kernels