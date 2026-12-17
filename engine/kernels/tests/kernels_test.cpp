// Unit tests for the "Kernels I" module (PR-036, RT-OP-003 dequantization /
// elementwise / logits-processing rows).
//
// The Q4_K expectations are golden vectors computed by hand from the layout
// record in okaki/kernels/quant.h; the fp16 expectations are exact
// IEEE 754 binary16 values.
//
// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// release build must not do for engine tests (#122).
#include "okaki/testing/assert_liveness.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

#include <cassert>

#include "okaki/kernels/dequant.h"
#include "okaki/kernels/elementwise.h"
#include "okaki/kernels/logits.h"
#include "okaki/kernels/quant.h"

using okaki::kernels::kQ4KBlockBytes;
using okaki::kernels::kQ4KElementsPerBlock;
using okaki::kernels::kQ4KQuantBytes;
using okaki::kernels::kQ4KScaleBytes;
using okaki::kernels::KernelStatus;

namespace {

void test_layout_constants() {
  static_assert(kQ4KBlockBytes == 2 + 2 + kQ4KScaleBytes + kQ4KQuantBytes,
                "Q4_K block must be d + dmin + scales + qs");
  static_assert(kQ4KElementsPerBlock == std::size_t{8} * 32,
                "eight 32-element sub-blocks");
}

void test_fp16_exact_values() {
  using okaki::kernels::fp16_to_fp32;
  assert(fp16_to_fp32(0x0000) == 0.0f);
  assert(std::signbit(fp16_to_fp32(0x8000)));  // -0.0 keeps the sign
  assert(fp16_to_fp32(0x3C00) == 1.0f);
  assert(fp16_to_fp32(0x3800) == 0.5f);
  assert(fp16_to_fp32(0xC000) == -2.0f);
  assert(fp16_to_fp32(0x4900) == 10.0f);
  assert(fp16_to_fp32(0x6400) == 1024.0f);
  assert(std::isinf(fp16_to_fp32(0x7C00)));
  assert(std::isnan(fp16_to_fp32(0x7E00)));
  // Smallest subnormal: exact power of two, so bit-exact equality holds.
  assert(fp16_to_fp32(0x0001) == std::ldexp(1.0f, -24));
  // Largest subnormal: 1023 * 2^-24.
  assert(fp16_to_fp32(0x03FF) == 1023.0f * std::ldexp(1.0f, -24));
}

std::vector<std::uint8_t> make_q4_k_block() {
  std::vector<std::uint8_t> block(kQ4KBlockBytes, 0);
  // Super-block scale d = 1.0 (0x3C00), minimum dmin = 0.5 (0x3800),
  // little-endian.
  block[0] = 0x00;
  block[1] = 0x3C;
  block[2] = 0x00;
  block[3] = 0x38;
  // scales field starts at offset 4: sub-block 0 scale = 2 (byte 4),
  // sub-block 1 scale = 5 (byte 5), sub-block 0 min code = 3 (byte 8).
  block[4 + 0] = 2;
  block[4 + 1] = 5;
  block[4 + 4] = 3;
  // qs field starts at offset 16: first quant byte 0x21 -> codes 1 and 2.
  block[16] = 0x21;
  return block;
}

void test_dequant_q4_k_golden_vectors() {
  // Block 1: d = 1.0, dmin = 0.5, sub-block 0 (sc = 2, m = 3), sub-block 1
  // (sc = 5, m = 0). Hand-computed from quant.h:
  //   elem 0:  (1*2)*1 - (0.5*3) = 0.5
  //   elem 1:  (1*2)*0 - (0.5*3) = -1.5   (zero quant code)
  //   elem 32: (1*5)*2 - (0.5*0) = 10     (high nibble of qs[0], sub-block 1)
  //   elem 64: all-zero scales/codes for sub-block 2 -> 0
  const std::vector<std::uint8_t> block = make_q4_k_block();
  std::vector<float> out(kQ4KElementsPerBlock, -1.0f);
  assert(okaki::kernels::dequantize_q4_k(block.data(), 1, out.data()) ==
         KernelStatus::kOk);
  assert(out[0] == 0.5f);
  assert(out[1] == -1.5f);
  assert(out[32] == 10.0f);
  assert(out[33] == 0.0f);
  assert(out[64] == 0.0f);
  assert(out[kQ4KElementsPerBlock - 1] == 0.0f);

  // Block 2 exercises the j >= 4 scale packing. Elements 128..191 form the
  // third 64-element group (sub-blocks 4 and 5, quant bytes qs[64..95]):
  // sub-block 5 has scale = ((scales[1] >> 6) << 4) | (scales[9] & 0x0F)
  // = (2 << 4) | 10 = 42 and min code = (scales[9] >> 4) = 7.
  // With d = 1.0 and dmin = 0 the minimum term drops out:
  //   elem 160: (1*42)*3 - (0*7) = 126    (high nibble of qs[64] = 0x30)
  std::vector<std::uint8_t> block2(kQ4KBlockBytes, 0);
  block2[0] = 0x00;
  block2[1] = 0x3C;  // d = 1.0
  block2[4 + 1] = 0x80;  // high 2 bits of sub-block 5 scale, from byte 1
  block2[4 + 9] = 0x7A;  // low 4 bits of scale = 0xA; min code = 7 in high nibble
  block2[16 + 64] = 0x30;  // qs[64]: low nibble 0 (elem 128), high 3 (elem 160)
  std::vector<float> out2(kQ4KElementsPerBlock, -1.0f);
  assert(okaki::kernels::dequantize_q4_k(block2.data(), 1, out2.data()) ==
         KernelStatus::kOk);
  assert(out2[160] == 126.0f);
  assert(out2[128] == 0.0f);  // low nibble of qs[96] is 0

  // Two blocks concatenate in element order.
  std::vector<std::uint8_t> two_blocks = block;
  two_blocks.insert(two_blocks.end(), block2.begin(), block2.end());
  std::vector<float> out3(2 * kQ4KElementsPerBlock, -1.0f);
  assert(okaki::kernels::dequantize_q4_k(two_blocks.data(), 2,
                                         out3.data()) == KernelStatus::kOk);
  assert(out3[0] == 0.5f);
  assert(out3[kQ4KElementsPerBlock] == out2[0]);
  assert(out3[2 * kQ4KElementsPerBlock - 1] == out2[kQ4KElementsPerBlock - 1]);
}

void test_dequant_q4_k_fails_closed() {
  std::vector<std::uint8_t> block = make_q4_k_block();
  std::vector<float> out(kQ4KElementsPerBlock, 7.0f);
  assert(okaki::kernels::dequantize_q4_k(nullptr, 1, out.data()) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::dequantize_q4_k(block.data(), 1, nullptr) ==
         KernelStatus::kInvalidArgument);
  // Zero blocks is a no-op success, not an error.
  assert(okaki::kernels::dequantize_q4_k(block.data(), 0, out.data()) ==
         KernelStatus::kOk);
  // A rejected call writes nothing.
  (void)okaki::kernels::dequantize_q4_k(nullptr, 1, out.data());
  for (float v : out) {
    assert(v == 7.0f);
  }
}

void test_elementwise() {
  const std::vector<float> a = {1.5f, -2.0f, 0.25f};
  const std::vector<float> b = {0.5f, 4.0f, -8.0f};
  std::vector<float> out(3, 0.0f);

  assert(okaki::kernels::elementwise_add(a.data(), b.data(), out.data(), 3) ==
         KernelStatus::kOk);
  assert(out[0] == 2.0f && out[1] == 2.0f && out[2] == -7.75f);

  assert(okaki::kernels::elementwise_mul(a.data(), b.data(), out.data(), 3) ==
         KernelStatus::kOk);
  assert(out[0] == 0.75f && out[1] == -8.0f && out[2] == -2.0f);

  assert(okaki::kernels::elementwise_scale(a.data(), 2.0f, out.data(), 3) ==
         KernelStatus::kOk);
  assert(out[0] == 3.0f && out[1] == -4.0f && out[2] == 0.5f);

  // Null buffers fail closed even when count is zero.
  assert(okaki::kernels::elementwise_add(nullptr, b.data(), out.data(), 0) ==
         KernelStatus::kInvalidArgument);
  // Zero count with valid pointers is a no-op success.
  assert(okaki::kernels::elementwise_add(a.data(), b.data(), out.data(), 0) ==
         KernelStatus::kOk);
}

void test_logits_temperature() {
  std::vector<float> logits = {1.0f, -2.0f, 0.0f};
  assert(okaki::kernels::logits_scale_temperature(logits.data(), 2.0f, 3) ==
         KernelStatus::kOk);
  assert(logits[0] == 0.5f && logits[1] == -1.0f && logits[2] == 0.0f);

  // Non-positive and non-finite temperatures are rejected.
  assert(okaki::kernels::logits_scale_temperature(logits.data(), 0.0f, 3) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::logits_scale_temperature(logits.data(), -1.0f, 3) ==
         KernelStatus::kInvalidArgument);
  const float inf = std::numeric_limits<float>::infinity();
  assert(okaki::kernels::logits_scale_temperature(logits.data(), inf, 3) ==
         KernelStatus::kInvalidArgument);

  // A single non-finite logit rejects the row and leaves it untouched.
  std::vector<float> dirty = {1.0f, inf, 0.5f};
  assert(okaki::kernels::logits_scale_temperature(dirty.data(), 2.0f, 3) ==
         KernelStatus::kInvalidArgument);
  assert(dirty[0] == 1.0f && dirty[2] == 0.5f);

  assert(okaki::kernels::logits_scale_temperature(nullptr, 1.0f, 3) ==
         KernelStatus::kInvalidArgument);
}

void test_logits_allowed_mask() {
  std::vector<float> logits = {1.0f, 2.0f, 3.0f, 4.0f};
  const std::uint8_t allowed[] = {0, 1, 0, 1};
  assert(okaki::kernels::logits_apply_allowed_mask(
             logits.data(), allowed, 4) == KernelStatus::kOk);
  const float neg_inf = -std::numeric_limits<float>::infinity();
  assert(logits[0] == neg_inf && logits[2] == neg_inf);
  assert(logits[1] == 2.0f && logits[3] == 4.0f);

  // An all-masked row is rejected and the row is left untouched.
  std::vector<float> fresh = {1.0f, 2.0f};
  const std::uint8_t none[] = {0, 0};
  assert(okaki::kernels::logits_apply_allowed_mask(fresh.data(), none, 2) ==
         KernelStatus::kInvalidArgument);
  assert(fresh[0] == 1.0f && fresh[1] == 2.0f);

  // Non-finite input logits are rejected.
  std::vector<float> dirty = {1.0f, neg_inf};
  const std::uint8_t ok_mask[] = {1, 1};
  assert(okaki::kernels::logits_apply_allowed_mask(
             dirty.data(), ok_mask, 2) == KernelStatus::kInvalidArgument);

  assert(okaki::kernels::logits_apply_allowed_mask(
             logits.data(), nullptr, 4) == KernelStatus::kInvalidArgument);
  assert(okaki::kernels::logits_apply_allowed_mask(
             nullptr, allowed, 4) == KernelStatus::kInvalidArgument);
}

}  // namespace

int main() {
  if (const int liveness = okaki::testing::guard_assertions_are_live();
      liveness != 0) {
    return liveness;
  }
  test_layout_constants();
  test_fp16_exact_values();
  test_dequant_q4_k_golden_vectors();
  test_dequant_q4_k_fails_closed();
  test_elementwise();
  test_logits_temperature();
  test_logits_allowed_mask();
  return 0;
}