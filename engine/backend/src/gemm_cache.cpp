#include "okaki/backend/gemm_cache.h"

namespace okaki::backend {
namespace {

// FNV-1a: small, dependency-free, and stable across rebuilds (unlike
// hashing pointer addresses), which keeps cache statistics reproducible.
constexpr std::size_t kFnvOffset = 14695981039346656037ULL;
constexpr std::size_t kFnvPrime = 1099511628211ULL;

void hash_bytes(std::size_t& state, const void* data, std::size_t bytes) noexcept {
  const auto* bytes_ptr = static_cast<const unsigned char*>(data);
  for (std::size_t i = 0; i < bytes; ++i) {
    state ^= bytes_ptr[i];
    state *= kFnvPrime;
  }
}

}  // namespace

std::size_t hash_gemm_key(const GemmKey& key) noexcept {
  std::size_t state = kFnvOffset;
  // Every RT-BE-009 field must participate: hash the key as one contiguous
  // POD block (the struct is standard-layout with no padding dependencies
  // the compiler may change meaningfully between runs of the same build).
  hash_bytes(state, &key, sizeof(GemmKey));
  return state;
}

bool gemm_key_has_gpu_identity(const GemmKey& key) noexcept {
  for (char c : key.gpu_uuid) {
    if (c != '\0') return true;
  }
  for (char c : key.gpu_arch) {
    if (c != '\0') return true;
  }
  return false;
}

bool gemm_key_is_cacheable(const GemmKey& key) noexcept {
  return gemm_key_has_gpu_identity(key) && key.op.m != 0 && key.op.n != 0 && key.op.k != 0;
}

std::optional<GemmPlan> GemmAlgorithmCache::find(const GemmKey& key) noexcept {
  auto it = entries_.find(hash_gemm_key(key));
  if (it == entries_.end()) {
    misses_ += 1;
    return std::nullopt;
  }
  // The hash matches but the key could differ (hash collision): compare the
  // full key so RT-BE-010 rejection never depends on hash quality.
  if (!(it->second->key == key)) {
    misses_ += 1;
    return std::nullopt;
  }
  hits_ += 1;
  // Refresh recency: move the hit to the front of the LRU list.
  lru_.splice(lru_.begin(), lru_, it->second);
  return it->second->plan;
}

SeamError GemmAlgorithmCache::insert(const GemmKey& key, const GemmPlan& plan) noexcept {
  if (capacity_ == 0) return SeamError::kInvalidArgument;
  if (!gemm_key_is_cacheable(key)) return SeamError::kInvalidArgument;

  auto it = entries_.find(hash_gemm_key(key));
  if (it != entries_.end() && it->second->key == key) {
    // Replace in place and refresh recency.
    it->second->plan = plan;
    lru_.splice(lru_.begin(), lru_, it->second);
    return SeamError::kOk;
  }

  while (entries_.size() >= capacity_) {
    auto victim = std::prev(lru_.end());
    entries_.erase(hash_gemm_key(victim->key));
    lru_.erase(victim);
    evictions_ += 1;
  }

  lru_.emplace_front(Entry{key, plan});
  entries_[hash_gemm_key(key)] = lru_.begin();
  return SeamError::kOk;
}

void GemmAlgorithmCache::clear() noexcept {
  lru_.clear();
  entries_.clear();
}

}  // namespace okaki::backend