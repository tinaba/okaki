#include "okaki/kernels/rope.h"

#include <cmath>
#include <cstddef>
#include <vector>

namespace okaki::kernels {

KernelStatus rope_apply(const float* in, float* out, std::size_t head_dim,
                        long long position, float theta_base) {
  if (in == nullptr || out == nullptr) {
    return KernelStatus::kInvalidArgument;
  }
  if (head_dim < 2 || head_dim % 2 != 0) {
    return KernelStatus::kInvalidArgument;
  }
  if (position < 0 || !std::isfinite(theta_base) || theta_base <= 1.0f) {
    return KernelStatus::kInvalidArgument;
  }
  for (std::size_t i = 0; i < head_dim; ++i) {
    if (!std::isfinite(in[i])) {
      return KernelStatus::kInvalidArgument;
    }
  }
  const std::size_t half = head_dim / 2;
  // Precompute all pair rotations so `out` may alias `in`.
  std::vector<float> rotated(head_dim);
  const double pos = static_cast<double>(position);
  for (std::size_t i = 0; i < half; ++i) {
    // angle_i = position / theta_base^(2i / head_dim)
    const double exponent =
        2.0 * static_cast<double>(i) / static_cast<double>(head_dim);
    const double angle = pos / std::pow(static_cast<double>(theta_base), exponent);
    const double cos_a = std::cos(angle);
    const double sin_a = std::sin(angle);
    const double first = static_cast<double>(in[i]);
    const double second = static_cast<double>(in[i + half]);
    rotated[i] = static_cast<float>(first * cos_a - second * sin_a);
    rotated[i + half] = static_cast<float>(second * cos_a + first * sin_a);
  }
  for (std::size_t i = 0; i < head_dim; ++i) {
    out[i] = rotated[i];
  }
  return KernelStatus::kOk;
}

}  // namespace okaki::kernels