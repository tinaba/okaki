#include "okaki/kernels/kv_cache.h"

#include <cmath>

namespace okaki::kernels {
namespace {

// Fails closed on null buffers and non-positive geometry.
KernelStatus validate_cache(const KVCacheView& cache, std::size_t head,
                            std::size_t position) {
  if (cache.keys == nullptr || cache.values == nullptr) {
    return KernelStatus::kInvalidArgument;
  }
  if (cache.num_heads == 0 || cache.max_tokens == 0 || cache.head_dim == 0) {
    return KernelStatus::kInvalidArgument;
  }
  if (head >= cache.num_heads || position >= cache.max_tokens) {
    return KernelStatus::kInvalidArgument;
  }
  return KernelStatus::kOk;
}

std::size_t row_index(const KVCacheView& cache, std::size_t head,
                      std::size_t position) {
  return (head * cache.max_tokens + position) * cache.head_dim;
}

float* slot_row(KVCacheView& cache, KVSlot slot, std::size_t head,
                std::size_t position) {
  float* const rows = slot == KVSlot::kKeys ? cache.keys : cache.values;
  return rows + row_index(cache, head, position);
}

const float* slot_row(const KVCacheView& cache, KVSlot slot, std::size_t head,
                      std::size_t position) {
  const float* const rows = slot == KVSlot::kKeys ? cache.keys : cache.values;
  return rows + row_index(cache, head, position);
}

}  // namespace

KernelStatus kv_cache_write(KVCacheView& cache, KVSlot slot, std::size_t head,
                            std::size_t position, const float* src) {
  if (src == nullptr) {
    return KernelStatus::kInvalidArgument;
  }
  if (KernelStatus status = validate_cache(cache, head, position);
      status != KernelStatus::kOk) {
    return status;
  }
  for (std::size_t d = 0; d < cache.head_dim; ++d) {
    if (!std::isfinite(src[d])) {
      return KernelStatus::kInvalidArgument;
    }
  }
  // Whole row validated: a rejected write never partially updates the row.
  float* const row = slot_row(cache, slot, head, position);
  for (std::size_t d = 0; d < cache.head_dim; ++d) {
    row[d] = src[d];
  }
  return KernelStatus::kOk;
}

KernelStatus kv_cache_read(const KVCacheView& cache, KVSlot slot,
                           std::size_t head, std::size_t position, float* dst) {
  if (dst == nullptr) {
    return KernelStatus::kInvalidArgument;
  }
  if (KernelStatus status = validate_cache(cache, head, position);
      status != KernelStatus::kOk) {
    return status;
  }
  const float* const row = slot_row(cache, slot, head, position);
  for (std::size_t d = 0; d < cache.head_dim; ++d) {
    dst[d] = row[d];
  }
  return KernelStatus::kOk;
}

}  // namespace okaki::kernels