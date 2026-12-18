#include "okaki/kernels/logits.h"

#include <cmath>
#include <limits>

namespace okaki::kernels {

KernelStatus logits_scale_temperature(float* logits, float temperature,
                                      std::size_t vocab_size) {
  if (logits == nullptr) {
    return KernelStatus::kInvalidArgument;
  }
  if (!std::isfinite(temperature) || temperature <= 0.0f) {
    return KernelStatus::kInvalidArgument;
  }
  // Validate the whole row first so a rejection never leaves the row
  // partially scaled.
  for (std::size_t i = 0; i < vocab_size; ++i) {
    if (!std::isfinite(logits[i])) {
      return KernelStatus::kInvalidArgument;
    }
  }
  for (std::size_t i = 0; i < vocab_size; ++i) {
    logits[i] /= temperature;
  }
  return KernelStatus::kOk;
}

KernelStatus logits_apply_allowed_mask(float* logits,
                                       const std::uint8_t* allowed,
                                       std::size_t vocab_size) {
  if (logits == nullptr || allowed == nullptr) {
    return KernelStatus::kInvalidArgument;
  }
  bool any_allowed = false;
  for (std::size_t i = 0; i < vocab_size; ++i) {
    if (!std::isfinite(logits[i])) {
      return KernelStatus::kInvalidArgument;
    }
    any_allowed = any_allowed || (allowed[i] != 0);
  }
  if (!any_allowed) {
    // Every token masked: the row could never sample. Reject so the caller
    // fails closed instead of serving an unsamplable distribution.
    return KernelStatus::kInvalidArgument;
  }
  for (std::size_t i = 0; i < vocab_size; ++i) {
    if (allowed[i] == 0) {
      logits[i] = -std::numeric_limits<float>::infinity();
    }
  }
  return KernelStatus::kOk;
}

}  // namespace okaki::kernels