#pragma once

#include <cstddef>

#include "okaki/kernels/status.h"

namespace okaki::kernels {

// KV-cache read/write ops (PR-038, Kernels III; RT-OP-003 "KV ops").
//
// Layout record (portable scalar reference; the CUDA body lands behind the
// backend seam and is validated against these functions, RT-OP-007):
//   - Both key and value buffers use one row-major layout:
//         element (head, position, d) is at [head][position][d],
//         row stride = head_dim, head stride = max_tokens * head_dim.
//   - One token position holds one vector per head; positions are absolute
//     token indices within the cache (causality is the caller's responsibility:
//     only write and read positions < the current sequence length).
//   - The view carries no ownership; the owning module (exec / kv manager)
//     allocates the buffers.
//
// All functions fail closed: null buffers, head >= num_heads,
// position >= max_tokens, head_dim == 0, non-finite sources, and non-finite
// view parameters are rejected with KernelStatus::kInvalidArgument, and a
// rejected write never partially updates the cache row.
struct KVCacheView {
  float* keys;    // [num_heads][max_tokens][head_dim], row-major
  float* values;  // [num_heads][max_tokens][head_dim], row-major
  std::size_t num_heads;
  std::size_t max_tokens;
  std::size_t head_dim;
};

// Which tensor of the (head, position) row a read/write targets.
enum class KVSlot { kKeys, kValues };

// Writes one head-vector at (head, position) into the selected slot:
// row <- src[0..head_dim).
KernelStatus kv_cache_write(KVCacheView& cache, KVSlot slot, std::size_t head,
                            std::size_t position, const float* src);

// Reads one head-vector at (head, position) from the selected slot into
// dst[0..head_dim).
KernelStatus kv_cache_read(const KVCacheView& cache, KVSlot slot,
                           std::size_t head, std::size_t position, float* dst);

}  // namespace okaki::kernels