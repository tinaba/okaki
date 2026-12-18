// Logits-processing kernels (PR-036 "Kernels I", design §4.1; RT-OP-003
// coverage "logits processing"): the final vocabulary-axis transforms before
// sampling on the generation path. Portable scalar reference
// implementations; softmax and sampling are separate matrix rows
// (PR-037 / PR-041).
//
// Both operations validate the whole row before writing anything, so a
// rejected row is never left partially transformed (fail closed).
#pragma once

#include <cstddef>
#include <cstdint>

#include "okaki/kernels/status.h"

namespace okaki::kernels {

/// In-place temperature scaling: logits[i] /= temperature. `temperature`
/// must be finite and > 0 and every logit must be finite. Apply before
/// masking (masking introduces -inf entries, which this rejects).
KernelStatus logits_scale_temperature(float* logits, float temperature,
                                      std::size_t vocab_size);

/// In-place allow-list mask: logits[i] is set to -infinity wherever
/// allowed[i] == 0. Every logit must be finite, and an all-masked row is
/// rejected: it could never sample a token, so the caller fails closed
/// instead of emitting an unsamplable distribution.
KernelStatus logits_apply_allowed_mask(float* logits,
                                       const std::uint8_t* allowed,
                                       std::size_t vocab_size);

}  // namespace okaki::kernels