#include "okaki/kernels/softmax.h"

#include <cmath>
#include <cstddef>
#include <limits>

namespace okaki::kernels {

KernelStatus softmax(const float* in, float* out, std::size_t count) {
  if (in == nullptr || out == nullptr || count == 0) {
    return KernelStatus::kInvalidArgument;
  }
  // Validate the whole row before writing so a rejected row is never
  // partially transformed.
  float max_value = -std::numeric_limits<float>::infinity();
  for (std::size_t i = 0; i < count; ++i) {
    if (!std::isfinite(in[i])) {
      return KernelStatus::kInvalidArgument;
    }
    if (in[i] > max_value) {
      max_value = in[i];
    }
  }
  double sum = 0.0;
  for (std::size_t i = 0; i < count; ++i) {
    sum += std::exp(static_cast<double>(in[i] - max_value));
  }
  const double inv_sum = 1.0 / sum;
  for (std::size_t i = 0; i < count; ++i) {
    out[i] = static_cast<float>(std::exp(static_cast<double>(in[i] - max_value)) * inv_sum);
  }
  return KernelStatus::kOk;
}

}  // namespace okaki::kernels