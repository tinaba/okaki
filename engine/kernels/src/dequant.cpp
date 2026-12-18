#include "okaki/kernels/dequant.h"

#include <cstring>

namespace okaki::kernels {
namespace {

std::uint16_t read_u16_le(const std::uint8_t* p) noexcept {
  const std::uint16_t lo = static_cast<std::uint16_t>(p[0]);
  const std::uint16_t hi =
      static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
  return static_cast<std::uint16_t>(lo | hi);
}

/// Decodes the 6-bit scale and min code of sub-block `j` from the packed
/// 12-byte scale field (layout record: quant.h). `j` is always in 0..7.
void get_scale_min_k4(int j, const std::uint8_t* scales,
                      std::uint8_t* scale, std::uint8_t* min_code) noexcept {
  if (j < 4) {
    *scale = static_cast<std::uint8_t>(scales[j] & 0x3F);
    *min_code = static_cast<std::uint8_t>(scales[j + 4] & 0x3F);
  } else {
    *scale = static_cast<std::uint8_t>(
        (scales[j + 4] & 0x0F) | ((static_cast<unsigned>(scales[j - 4] >> 6) << 4) & 0x3F));
    *min_code = static_cast<std::uint8_t>(
        (scales[j + 4] >> 4) | ((static_cast<unsigned>(scales[j] >> 6) << 4) & 0x3F));
  }
}

}  // namespace

float fp16_to_fp32(std::uint16_t half) noexcept {
  const std::uint32_t sign = static_cast<std::uint32_t>(half & 0x8000u) << 16;
  const unsigned exponent = (half >> 10) & 0x1Fu;
  const std::uint32_t mantissa = half & 0x03FFu;

  std::uint32_t bits = sign;
  if (exponent == 0) {
    if (mantissa != 0) {
      // Subnormal half: normalize the mantissa into the implicit-1
      // position. Each left shift halves the value, so the resulting
      // biased exponent is 113 - shift (binary16 subnormal base 2^-24
      // against binary32 bias 127 and minimum normal exponent 1 - 127).
      unsigned shift = 0;
      std::uint32_t m = mantissa;
      while ((m & 0x0400u) == 0u) {
        m <<= 1;
        ++shift;
      }
      bits = sign | ((113u - shift) << 23) | ((m & 0x03FFu) << 13);
    }
    // exponent == 0 && mantissa == 0 is +/-0: bits stays at the sign bit.
  } else if (exponent == 0x1Fu) {
    // Infinity (mantissa 0) or NaN (mantissa != 0).
    bits = sign | 0x7F800000u | (mantissa << 13);
  } else {
    bits = sign | ((exponent + 112u) << 23) | (mantissa << 13);
  }

  float out = 0.0f;
  std::memcpy(&out, &bits, sizeof(out));
  return out;
}

KernelStatus dequantize_q4_k(const void* blocks, std::size_t block_count,
                             float* out_weights) {
  if (blocks == nullptr || out_weights == nullptr) {
    return KernelStatus::kInvalidArgument;
  }

  const std::uint8_t* src = static_cast<const std::uint8_t*>(blocks);
  float* dst = out_weights;
  for (std::size_t block = 0; block < block_count; ++block) {
    const std::uint8_t* p = src + block * kQ4KBlockBytes;
    const float d = fp16_to_fp32(read_u16_le(p));
    const float dmin = fp16_to_fp32(read_u16_le(p + 2));
    const std::uint8_t* scales = p + 4;
    const std::uint8_t* qs = p + 4 + kQ4KScaleBytes;

    int sub_block = 0;
    // Each 64-element group covers one sub-block pair: the low nibbles of
    // its 32 quantization bytes are the first 32 weights, the high nibbles
    // the next 32 (see quant.h).
    for (std::size_t group = 0; group < kQ4KElementsPerBlock; group += 64) {
      std::uint8_t scale0 = 0;
      std::uint8_t min0 = 0;
      std::uint8_t scale1 = 0;
      std::uint8_t min1 = 0;
      get_scale_min_k4(sub_block, scales, &scale0, &min0);
      get_scale_min_k4(sub_block + 1, scales, &scale1, &min1);
      (void)group;

      const float d_lo = d * static_cast<float>(scale0);
      const float m_lo = dmin * static_cast<float>(min0);
      const float d_hi = d * static_cast<float>(scale1);
      const float m_hi = dmin * static_cast<float>(min1);
      for (std::size_t l = 0; l < kQ4KSubBlockElements; ++l) {
        dst[l] = d_lo * static_cast<float>(qs[l] & 0x0F) - m_lo;
      }
      for (std::size_t l = 0; l < kQ4KSubBlockElements; ++l) {
        dst[kQ4KSubBlockElements + l] =
            d_hi * static_cast<float>(qs[l] >> 4) - m_hi;
      }
      dst += 64;
      qs += kQ4KSubBlockElements;
      sub_block += 2;
    }
  }
  return KernelStatus::kOk;
}

}  // namespace okaki::kernels