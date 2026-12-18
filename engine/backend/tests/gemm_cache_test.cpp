// Contract tests for the bounded GEMM algorithm-plan cache (RT-BE-009/010):
// every compatibility field must be part of the key (any difference is a
// miss), the cache must stay bounded (LRU eviction), and degraded keys or
// misconfigurations must be rejected instead of silently cached.
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <utility>

#include "okaki/backend/gemm_cache.h"

namespace {

int g_failures = 0;

#define CHECK_OK(expr)                                             \
  do {                                                             \
    auto okaki_gemm_error = (expr);                                \
    if (okaki_gemm_error != okaki::backend::SeamError::kOk) {      \
      std::abort();                                                \
    }                                                              \
  } while (false)

#define CHECK_TRUE(cond)          \
  do {                            \
    if (!(cond)) {                \
      std::abort();               \
    }                             \
  } while (false)

using okaki::backend::GemmKey;
using okaki::backend::GemmPlan;

/// One canonical, fully stamped cacheable key.
GemmKey make_key() noexcept {
  GemmKey key{};
  std::snprintf(key.gpu_uuid.data(), key.gpu_uuid.size(), "GPU-mock-uuid");
  std::snprintf(key.gpu_arch.data(), key.gpu_arch.size(), "sm_86");
  std::snprintf(key.driver_version.data(), key.driver_version.size(), "560.30.02");
  std::snprintf(key.runtime_version.data(), key.runtime_version.size(), "12060");
  std::snprintf(key.library_version.data(), key.library_version.size(), "12060");
  key.op.transpose_a = false;
  key.op.transpose_b = false;
  key.op.m = 1024;
  key.op.n = 1024;
  key.op.k = 512;
  key.op.type_a = okaki::backend::GemmDataType::kFp32;
  key.op.type_b = okaki::backend::GemmDataType::kFp32;
  key.op.type_d = okaki::backend::GemmDataType::kFp32;
  key.op.compute_type = 0;
  key.layout.layout = 0;
  key.layout.leading_dim_a = 1024;
  key.layout.leading_dim_b = 1024;
  key.layout.leading_dim_d = 1024;
  key.layout.batch_count = 1;
  key.workspace_limit_bytes = 1ULL << 20;
  key.device_index = 0;
  return key;
}

GemmPlan make_plan(unsigned char marker) noexcept {
  GemmPlan plan{};
  for (auto& byte : plan) byte = marker;
  return plan;
}

void test_find_miss_on_empty_cache() {
  okaki::backend::GemmAlgorithmCache cache(4);
  CHECK_TRUE(!cache.find(make_key()).has_value());
  CHECK_TRUE(cache.miss_count() == 1);
  CHECK_TRUE(cache.hit_count() == 0);
}

void test_hit_roundtrip() {
  okaki::backend::GemmAlgorithmCache cache(4);
  const GemmKey key = make_key();
  const GemmPlan plan = make_plan(0xA5);
  CHECK_OK(cache.insert(key, plan));
  auto found = cache.find(key);
  CHECK_TRUE(found.has_value());
  CHECK_TRUE(*found == plan);
  CHECK_TRUE(cache.hit_count() == 1);
  CHECK_TRUE(cache.miss_count() == 0);
  CHECK_TRUE(cache.size() == 1);
}

/// RT-BE-010: any single compatibility-field difference is a miss. One
/// mutation per RT-BE-009 key field, including sub-fields of the op
/// signature and layout.
void test_every_field_is_part_of_the_key() {
  const std::function<void(GemmKey&)> mutations[] = {
      // Environment (RT-BE-009): GPU identity, driver/runtime/library.
      [](GemmKey& k) { k.gpu_uuid[3] = 'X'; },
      [](GemmKey& k) { k.gpu_arch[3] = '9'; },
      [](GemmKey& k) { k.driver_version[2] = '9'; },
      [](GemmKey& k) { k.runtime_version[2] = '9'; },
      [](GemmKey& k) { k.library_version[2] = '9'; },
      // Op signature.
      [](GemmKey& k) { k.op.transpose_a = true; },
      [](GemmKey& k) { k.op.transpose_b = true; },
      [](GemmKey& k) { ++k.op.m; },
      [](GemmKey& k) { ++k.op.n; },
      [](GemmKey& k) { ++k.op.k; },
      [](GemmKey& k) { k.op.type_a = okaki::backend::GemmDataType::kFp16; },
      [](GemmKey& k) { k.op.type_b = okaki::backend::GemmDataType::kBf16; },
      [](GemmKey& k) { k.op.type_d = okaki::backend::GemmDataType::kFp16; },
      [](GemmKey& k) { k.op.compute_type = 2; },
      // Layout.
      [](GemmKey& k) { ++k.layout.layout; },
      [](GemmKey& k) { ++k.layout.leading_dim_a; },
      [](GemmKey& k) { ++k.layout.leading_dim_b; },
      [](GemmKey& k) { ++k.layout.leading_dim_d; },
      [](GemmKey& k) { ++k.layout.batch_count; },
      [](GemmKey& k) { ++k.layout.stride_a; },
      // Workspace limit and device selection.
      [](GemmKey& k) { k.workspace_limit_bytes += 1; },
      [](GemmKey& k) { ++k.device_index; },
  };

  for (const auto& mutate : mutations) {
    okaki::backend::GemmAlgorithmCache cache(4);
    CHECK_OK(cache.insert(make_key(), make_plan(0x11)));
    GemmKey variant = make_key();
    mutate(variant);
    CHECK_TRUE(!(variant == make_key()));
    CHECK_TRUE(!cache.find(variant).has_value());
  }
}

void test_lru_eviction_order() {
  okaki::backend::GemmAlgorithmCache cache(2);
  const GemmKey a = make_key();
  GemmKey b = make_key();
  ++b.op.m;
  GemmKey c = make_key();
  ++c.op.n;

  CHECK_OK(cache.insert(a, make_plan(1)));
  CHECK_OK(cache.insert(b, make_plan(2)));
  CHECK_TRUE(cache.size() == 2);
  // Touch `a` so `b` becomes the least-recently-used entry.
  CHECK_TRUE(cache.find(a).has_value());
  CHECK_OK(cache.insert(c, make_plan(3)));
  CHECK_TRUE(cache.size() == 2);
  CHECK_TRUE(cache.eviction_count() == 1);
  CHECK_TRUE(!cache.find(b).has_value());
  CHECK_TRUE(cache.find(a).has_value());
  CHECK_TRUE(cache.find(c).has_value());
}

void test_replace_in_place_for_same_key() {
  okaki::backend::GemmAlgorithmCache cache(2);
  const GemmKey key = make_key();
  CHECK_OK(cache.insert(key, make_plan(1)));
  CHECK_OK(cache.insert(key, make_plan(2)));
  CHECK_TRUE(cache.size() == 1);
  CHECK_TRUE(cache.eviction_count() == 0);
  auto found = cache.find(key);
  CHECK_TRUE(found.has_value());
  CHECK_TRUE(*found == make_plan(2));
}

void test_degraded_keys_and_capacity_are_rejected() {
  // Capacity 0 is a misuse and fails closed.
  okaki::backend::GemmAlgorithmCache zero(0);
  CHECK_TRUE(zero.insert(make_key(), make_plan(1)) == okaki::backend::SeamError::kInvalidArgument);

  // No GPU identity: the RT-BE-009 key is incomplete, never cached.
  okaki::backend::GemmAlgorithmCache cache(4);
  GemmKey anonymous = make_key();
  anonymous.gpu_uuid.fill('\0');
  anonymous.gpu_arch.fill('\0');
  CHECK_TRUE(cache.insert(anonymous, make_plan(1)) == okaki::backend::SeamError::kInvalidArgument);
  CHECK_TRUE(cache.size() == 0);

  // Zero op geometry is likewise not cacheable.
  GemmKey zero_m = make_key();
  zero_m.op.m = 0;
  CHECK_TRUE(cache.insert(zero_m, make_plan(1)) == okaki::backend::SeamError::kInvalidArgument);
  GemmKey zero_n = make_key();
  zero_n.op.n = 0;
  CHECK_TRUE(cache.insert(zero_n, make_plan(1)) == okaki::backend::SeamError::kInvalidArgument);
  GemmKey zero_k = make_key();
  zero_k.op.k = 0;
  CHECK_TRUE(cache.insert(zero_k, make_plan(1)) == okaki::backend::SeamError::kInvalidArgument);
  CHECK_TRUE(cache.size() == 0);

  // Architecture-only identity is sufficient (no NVML UUID required).
  GemmKey arch_only = make_key();
  arch_only.gpu_uuid.fill('\0');
  CHECK_TRUE(okaki::backend::gemm_key_is_cacheable(arch_only));
  CHECK_OK(cache.insert(arch_only, make_plan(1)));
}

void test_clear_resets_contents_not_statistics() {
  okaki::backend::GemmAlgorithmCache cache(4);
  CHECK_OK(cache.insert(make_key(), make_plan(1)));
  cache.clear();
  CHECK_TRUE(cache.size() == 0);
  CHECK_TRUE(!cache.find(make_key()).has_value());
}

}  // namespace

int main() {
  test_find_miss_on_empty_cache();
  test_hit_roundtrip();
  test_every_field_is_part_of_the_key();
  test_lru_eviction_order();
  test_replace_in_place_for_same_key();
  test_degraded_keys_and_capacity_are_rejected();
  test_clear_resets_contents_not_statistics();
  return g_failures == 0 ? 0 : 1;
}