// Unit tests for the "Kernels III" module (PR-038, RT-OP-003 attention /
// KV-cache read-write rows).
//
// Golden vectors are hand-computed closed forms with a 1e-5 tolerance;
// structural invariants (attention weights sum to one implicitly, cached
// rows beyond num_tokens are ignored) are asserted directly.
//
// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// release build must not do for engine tests (#122).
#include "okaki/testing/assert_liveness.h"

#include <cmath>
#include <cstddef>
#include <vector>

#include <cassert>

#include "okaki/kernels/attention.h"
#include "okaki/kernels/kv_cache.h"

using okaki::kernels::KernelStatus;
using okaki::kernels::KVCacheView;
using okaki::kernels::KVSlot;

namespace {

constexpr float kTolerance = 1e-5f;

bool near(float a, float b, float tol = kTolerance) {
  return std::fabs(a - b) <= tol;
}

// --- KV cache read/write ---------------------------------------------------

void test_kv_cache_round_trip() {
  // Own the buffers so the views stay valid.
  std::vector<float> keys(std::size_t{2} * 4 * 2, 0.0f);
  std::vector<float> values(std::size_t{2} * 4 * 2, 0.0f);
  KVCacheView cache{keys.data(), values.data(), 2, 4, 2};

  const float key_src[2] = {1.5f, -2.5f};
  const float value_src[2] = {0.5f, 7.0f};
  assert(okaki::kernels::kv_cache_write(cache, KVSlot::kKeys, 1, 3, key_src) ==
         KernelStatus::kOk);
  assert(okaki::kernels::kv_cache_write(cache, KVSlot::kValues, 1, 3,
                                        value_src) == KernelStatus::kOk);
  float dst[2] = {0.0f, 0.0f};
  assert(okaki::kernels::kv_cache_read(cache, KVSlot::kKeys, 1, 3, dst) ==
         KernelStatus::kOk);
  assert(dst[0] == 1.5f && dst[1] == -2.5f);
  assert(okaki::kernels::kv_cache_read(cache, KVSlot::kValues, 1, 3, dst) ==
         KernelStatus::kOk);
  assert(dst[0] == 0.5f && dst[1] == 7.0f);
  // Slots are independent: the keys row was not touched by the value write.
  assert(keys[(1 * 4 + 3) * 2 + 0] == 1.5f);
  assert(values[(1 * 4 + 3) * 2 + 0] == 0.5f);
}

void test_kv_cache_rejections() {
  // Geometry (1 head, 4 positions, head_dim 4) needs 1 * 4 * 4 = 16 slots.
  std::vector<float> keys(16, 0.0f);
  std::vector<float> values(16, 0.0f);
  KVCacheView cache{keys.data(), values.data(), 1, 4, 4};
  const float src[4] = {1.0f, 2.0f, 3.0f, 4.0f};
  float dst[4] = {9.0f, 9.0f, 9.0f, 9.0f};
  // Out-of-range head / position, null pointers, zero geometry.
  assert(okaki::kernels::kv_cache_write(cache, KVSlot::kKeys, 1, 0, src) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::kv_cache_write(cache, KVSlot::kKeys, 0, 4, src) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::kv_cache_write(cache, KVSlot::kKeys, 0, 0, nullptr) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::kv_cache_read(cache, KVSlot::kKeys, 0, 0, nullptr) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::kv_cache_read(cache, KVSlot::kKeys, 0, 4, dst) ==
         KernelStatus::kInvalidArgument);
  KVCacheView empty{keys.data(), values.data(), 0, 4, 4};
  assert(okaki::kernels::kv_cache_read(empty, KVSlot::kKeys, 0, 0, dst) ==
         KernelStatus::kInvalidArgument);
  // Non-finite source is rejected and leaves the row untouched.
  float bad[4] = {1.0f, std::nanf(""), 3.0f, 4.0f};
  assert(okaki::kernels::kv_cache_write(cache, KVSlot::kKeys, 0, 1, bad) ==
         KernelStatus::kInvalidArgument);
  assert(keys[1 * 4 + 0] == 0.0f && keys[1 * 4 + 1] == 0.0f);
}

// --- Attention -------------------------------------------------------------

void test_attention_uniform_scores() {
  // head_dim 2, one head. q = [1, 1]; k0 = [1, 0], k1 = [0, 1] give equal
  // scores 1/sqrt(2), so p = [0.5, 0.5] and out = (v0 + v1) / 2.
  std::vector<float> keys = {1.0f, 0.0f, 0.0f, 1.0f};
  std::vector<float> values = {1.0f, 2.0f, 3.0f, 1.0f};
  KVCacheView cache{keys.data(), values.data(), 1, 2, 2};
  const float query[2] = {1.0f, 1.0f};
  float out[2] = {0.0f, 0.0f};
  assert(okaki::kernels::attention_single_head(query, cache, 0, 2, out) ==
         KernelStatus::kOk);
  assert(near(out[0], 2.0f));
  assert(near(out[1], 1.5f));
}

void test_attention_golden_vector() {
  // q = [2, 0]; k0 = [1, 0], k1 = [-1, 0]: scores +/-2/sqrt(2), so
  // p0 = 0.9441928, p1 = 0.0558072; v0 = [1, 0], v1 = [0, 5].
  std::vector<float> keys = {1.0f, 0.0f, -1.0f, 0.0f};
  std::vector<float> values = {1.0f, 0.0f, 0.0f, 5.0f};
  KVCacheView cache{keys.data(), values.data(), 1, 2, 2};
  const float query[2] = {2.0f, 0.0f};
  float out[2] = {};
  assert(okaki::kernels::attention_single_head(query, cache, 0, 2, out) ==
         KernelStatus::kOk);
  assert(near(out[0], 0.9441928f, 1e-4f));
  assert(near(out[1], 0.2790361f, 1e-4f));
}

void test_attention_ignores_rows_beyond_num_tokens() {
  // Causality contract: rows >= num_tokens are never read. Position 1 holds
  // a sentinel; attending to only 1 token must equal a cache without it.
  std::vector<float> keys = {1.0f, 0.0f, 99.0f, 99.0f};
  std::vector<float> values = {1.0f, 2.0f, 99.0f, 99.0f};
  KVCacheView cache{keys.data(), values.data(), 1, 2, 2};
  const float query[2] = {1.0f, 1.0f};
  float out[2] = {};
  assert(okaki::kernels::attention_single_head(query, cache, 0, 1, out) ==
         KernelStatus::kOk);
  // Single token: p = [1], out = v0 = [1, 2] regardless of the sentinel.
  assert(near(out[0], 1.0f) && near(out[1], 2.0f));
}

void test_attention_rejections() {
  std::vector<float> keys = {1.0f, 0.0f};
  std::vector<float> values = {1.0f, 2.0f};
  KVCacheView cache{keys.data(), values.data(), 1, 1, 2};
  const float query[2] = {1.0f, 1.0f};
  float out[2] = {7.0f, 7.0f};
  assert(okaki::kernels::attention_single_head(nullptr, cache, 0, 1, out) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::attention_single_head(query, cache, 0, 1, nullptr) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::attention_single_head(query, cache, 1, 1, out) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::attention_single_head(query, cache, 0, 0, out) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::attention_single_head(query, cache, 0, 2, out) ==
         KernelStatus::kInvalidArgument);
  float bad_query[2] = {1.0f, std::nanf("")};
  assert(okaki::kernels::attention_single_head(bad_query, cache, 0, 1, out) ==
         KernelStatus::kInvalidArgument);
  // Rejected calls leave out untouched.
  assert(out[0] == 7.0f && out[1] == 7.0f);
  // Non-finite cached rows fail closed too.
  keys[0] = std::nanf("");
  assert(okaki::kernels::attention_single_head(query, cache, 0, 1, out) ==
         KernelStatus::kInvalidArgument);
}

}  // namespace

int main() {
  if (int guard = okaki::testing::guard_assertions_are_live(); guard != 0) {
    return guard;
  }
  test_kv_cache_round_trip();
  test_kv_cache_rejections();
  test_attention_uniform_scores();
  test_attention_golden_vector();
  test_attention_ignores_rows_beyond_num_tokens();
  test_attention_rejections();
  return 0;
}