// Bounded algorithm-plan cache for GEMM selection (RT-BE-009/RT-BE-010,
// design §11 leak policy: "cuBLASLt plans cached in a bounded map keyed per
// RT-BE-009 (evict + recreate on miss)"). Vendor-neutral: entries are opaque
// fixed-size plan payloads keyed by the full GemmKey compatibility key;
// vendors interpret the payload bytes inside their adapters.
#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <optional>
#include <unordered_map>

#include "okaki/backend/gemm.h"
#include "okaki/backend/seam.h"

namespace okaki::backend {

/// FNV-1a over the full GemmKey so every RT-BE-009 field participates in
/// hashing; adapters and tests share this one hash.
std::size_t hash_gemm_key(const GemmKey& key) noexcept;

/// True when the key carries a GPU identity (UUID or architecture) — without
/// it the RT-BE-009 key is incomplete and must never be cached.
bool gemm_key_has_gpu_identity(const GemmKey& key) noexcept;

/// True when the key is complete enough to cache against (RT-BE-009).
bool gemm_key_is_cacheable(const GemmKey& key) noexcept;

/// Opaque vendor plan payload: fixed 64 bytes is exactly the size of a
/// cuBLASLt `cublasLtMatmulAlgo_t` (8 x 64-bit); other adapters use whatever
/// fits. The cache stays vendor-neutral by treating this as uninterpreted
/// bytes.
using GemmPlan = std::array<unsigned char, 64>;

/// Bounded LRU cache of vendor algorithm plans.
///
/// `find` matches the complete key exactly: any compatibility difference
/// (GPU identity, driver/runtime/library version, op signature, data type,
/// layout, or workspace limit) is a miss, so a cached algorithm is never
/// reused under a differing key (RT-BE-010). On a miss the caller recreates
/// the plan and `insert`s it; when the cache is full, insertion evicts the
/// least-recently-used entry so the cache cannot grow without bound.
class GemmAlgorithmCache {
 public:
  /// `capacity` of 0 is rejected at insert time (fail closed on misuse).
  explicit GemmAlgorithmCache(std::size_t capacity) noexcept : capacity_(capacity) {}

  std::size_t capacity() const noexcept { return capacity_; }
  std::size_t size() const noexcept { return entries_.size(); }
  std::size_t eviction_count() const noexcept { return evictions_; }
  std::size_t hit_count() const noexcept { return hits_; }
  std::size_t miss_count() const noexcept { return misses_; }

  /// Exact-key lookup; a hit refreshes the entry's recency. Returns
  /// nullopt on any key difference (RT-BE-010).
  std::optional<GemmPlan> find(const GemmKey& key) noexcept;

  /// Insert (or replace) the plan for `key`, evicting the least-recently-used
  /// entry when full. Keys that are not cacheable per RT-BE-009 (no GPU
  /// identity) and zero capacity are rejected with kInvalidArgument; the
  /// cache never stores a degraded key.
  SeamError insert(const GemmKey& key, const GemmPlan& plan) noexcept;

  void clear() noexcept;

 private:
  struct Entry {
    GemmKey key;
    GemmPlan plan{};
  };

  std::size_t capacity_;
  std::size_t evictions_ = 0;
  std::size_t hits_ = 0;
  std::size_t misses_ = 0;
  std::list<Entry> lru_;  // front = most recently used
  std::unordered_map<std::size_t, std::list<Entry>::iterator> entries_;
};

}  // namespace okaki::backend