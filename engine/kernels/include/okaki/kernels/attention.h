#pragma once

#include <cstddef>

#include "okaki/kernels/kv_cache.h"
#include "okaki/kernels/status.h"

namespace okaki::kernels {

// Scaled dot-product attention over cached keys/values for a single head
// (PR-038, Kernels III; RT-OP-003 "attention").
//
// Semantics (portable scalar reference; CUDA body via backend seam):
//   score_i = dot(query, K[head][i]) / sqrt(head_dim),  i in [0, num_tokens)
//   p       = softmax(score)                            (max-subtracted)
//   out     = sum_i p_i * V[head][i]
// Dots, softmax, and the weighted sum accumulate in double precision; only
// the final output is stored as float. Causality is the caller's
// responsibility: pass num_tokens = the number of tokens written so far.
//
// Fails closed on null pointers, head >= num_heads, num_tokens == 0,
// num_tokens > max_tokens, head_dim == 0, and any non-finite query or
// cached row; a rejected call never writes to out.
//
// RoPE (Kernels II) is applied by the caller before kv_cache_write; this
// kernel composes with it but does not invoke it (design §4.1 kernel table).
KernelStatus attention_single_head(const float* query, const KVCacheView& cache,
                                   std::size_t head, std::size_t num_tokens,
                                   float* out);

}  // namespace okaki::kernels