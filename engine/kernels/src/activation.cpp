#include "okaki/kernels/activation.h"

#include <cmath>
#include <cstddef>

namespace okaki::kernels {
namespace {

// sqrt(2/pi), the coefficient of the tanh-approximation GELU.
constexpr double kGeluSqrt2OverPi = 0.7978845608028654;
constexpr double kGeluCoefficient = 0.044715;

KernelStatus validate_input(const float* in, float* out, std::size_t count) {
  if (in == nullptr || out == nullptr) {
    return KernelStatus::kInvalidArgument;
  }
  for (std::size_t i = 0; i < count; ++i) {
    if (!std::isfinite(in[i])) {
      return KernelStatus::kInvalidArgument;
    }
  }
  return KernelStatus::kOk;
}

// Overflow-safe sigmoid: branches on the sign so exp() never overflows.
float stable_sigmoid(float x) {
  if (x >= 0.0f) {
    return 1.0f / (1.0f + std::exp(-x));
  }
  const float e = std::exp(x);
  return e / (1.0f + e);
}

}  // namespace

KernelStatus activation_silu(const float* in, float* out, std::size_t count) {
  if (KernelStatus status = validate_input(in, out, count);
      status != KernelStatus::kOk) {
    return status;
  }
  for (std::size_t i = 0; i < count; ++i) {
    out[i] = in[i] * stable_sigmoid(in[i]);
  }
  return KernelStatus::kOk;
}

KernelStatus activation_gelu_tanh(const float* in, float* out,
                                  std::size_t count) {
  if (KernelStatus status = validate_input(in, out, count);
      status != KernelStatus::kOk) {
    return status;
  }
  for (std::size_t i = 0; i < count; ++i) {
    const double x = static_cast<double>(in[i]);
    const double inner =
        kGeluSqrt2OverPi * (x + kGeluCoefficient * x * x * x);
    out[i] = static_cast<float>(0.5 * x * (1.0 + std::tanh(inner)));
  }
  return KernelStatus::kOk;
}

KernelStatus activation_relu(const float* in, float* out, std::size_t count) {
  if (KernelStatus status = validate_input(in, out, count);
      status != KernelStatus::kOk) {
    return status;
  }
  for (std::size_t i = 0; i < count; ++i) {
    out[i] = in[i] > 0.0f ? in[i] : 0.0f;
  }
  return KernelStatus::kOk;
}

}  // namespace okaki::kernels