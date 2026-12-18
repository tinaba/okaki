// Quantization format records for the kernel layer (design §4.1, RT-OP-003).
//
// The Q4_K block layout below is this project's independent record of the
// public GGUF quantization formats (REF-002/REF-003: implemented from the
// public specification; no reference-runtime code is reused or linked).
//
// A Q4_K block stores 256 weights in exactly 144 bytes:
//
//   offset  size  field    meaning
//   0       2     d        IEEE 754 binary16 super-block scale
//   2       2     dmin     IEEE 754 binary16 super-block minimum
//   4       12    scales   packed 6-bit sub-block scales and minimums
//   16      128   qs       256 four-bit codes, two per byte (low nibble first)
//
// The 256 weights form eight sub-blocks of 32 elements. Weight i of
// sub-block j dequantizes to  (d * scale[j]) * q_i - (dmin * min_code[j]),
// where scale[j] and min_code[j] are 6-bit values decoded from `scales`:
//
//   - sub-blocks 0..3: scale in bits 0..5 of byte j, min code in bits 0..5
//     of byte j+4;
//   - sub-blocks 4..7: low 4 bits of the scale from byte j+4 and high 2
//     bits from bits 6..7 of byte j-4; low 4 bits of the min code from
//     byte j+4 and high 2 bits from bits 6..7 of byte j.
//
// Within each 64-element group (a sub-block pair), the low nibbles of the
// 32 quantization bytes are the first 32 weights and the high nibbles are
// the next 32 weights.
#pragma once

#include <cstddef>
#include <cstdint>

namespace okaki::kernels {

inline constexpr std::size_t kQ4KElementsPerBlock = 256;
inline constexpr std::size_t kQ4KBlockBytes = 144;
inline constexpr std::size_t kQ4KSubBlockElements = 32;
inline constexpr std::size_t kQ4KSubBlocks = 8;
inline constexpr std::size_t kQ4KScaleBytes = 12;
inline constexpr std::size_t kQ4KQuantBytes = 128;

/// IEEE 754 binary16 -> binary32. Exact, never rounds: the encoding follows
/// the public IEEE 754 specification, including subnormals, infinities, and
/// NaNs. GGUF stores quantization super-block scales as binary16.
float fp16_to_fp32(std::uint16_t half) noexcept;

}  // namespace okaki::kernels