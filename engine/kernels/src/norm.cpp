#include "okaki/kernels/norm.h"

#include <cmath>
#include <cstddef>

namespace okaki::kernels {
namespace {

// Fails closed on null pointers, non-positive dimension, negative epsilon,
// and any non-finite input or parameter float.
KernelStatus validate_row(const float* x, std::size_t dim, float eps) {
  if (x == nullptr || dim == 0) {
    return KernelStatus::kInvalidArgument;
  }
  if (!std::isfinite(eps) || eps < 0.0f) {
    return KernelStatus::kInvalidArgument;
  }
  for (std::size_t i = 0; i < dim; ++i) {
    if (!std::isfinite(x[i])) {
      return KernelStatus::kInvalidArgument;
    }
  }
  return KernelStatus::kOk;
}

KernelStatus validate_pair(const float* a, const float* b, std::size_t dim) {
  if (a == nullptr || b == nullptr) {
    return KernelStatus::kInvalidArgument;
  }
  for (std::size_t i = 0; i < dim; ++i) {
    if (!std::isfinite(a[i]) || !std::isfinite(b[i])) {
      return KernelStatus::kInvalidArgument;
    }
  }
  return KernelStatus::kOk;
}

}  // namespace

KernelStatus rmsnorm(const float* x, const float* weight, float eps,
                     float* out, std::size_t dim) {
  if (out == nullptr || weight == nullptr) {
    return KernelStatus::kInvalidArgument;
  }
  if (KernelStatus status = validate_row(x, dim, eps);
      status != KernelStatus::kOk) {
    return status;
  }
  if (KernelStatus status = validate_pair(weight, x, dim);
      status != KernelStatus::kOk) {
    return status;
  }
  double sum_squares = 0.0;
  for (std::size_t i = 0; i < dim; ++i) {
    sum_squares += static_cast<double>(x[i]) * static_cast<double>(x[i]);
  }
  const float inv_rms = 1.0f / std::sqrt(
                                   static_cast<float>(sum_squares /
                                                      static_cast<double>(dim)) +
                                   eps);
  for (std::size_t i = 0; i < dim; ++i) {
    out[i] = x[i] * inv_rms * weight[i];
  }
  return KernelStatus::kOk;
}

KernelStatus layernorm(const float* x, const float* gamma, const float* beta,
                       float eps, float* out, std::size_t dim) {
  if (out == nullptr) {
    return KernelStatus::kInvalidArgument;
  }
  if (KernelStatus status = validate_row(x, dim, eps);
      status != KernelStatus::kOk) {
    return status;
  }
  if (KernelStatus status = validate_pair(gamma, x, dim);
      status != KernelStatus::kOk) {
    return status;
  }
  if (KernelStatus status = validate_pair(beta, x, dim);
      status != KernelStatus::kOk) {
    return status;
  }
  double sum = 0.0;
  for (std::size_t i = 0; i < dim; ++i) {
    sum += static_cast<double>(x[i]);
  }
  const double mean = sum / static_cast<double>(dim);
  double sum_squares = 0.0;
  for (std::size_t i = 0; i < dim; ++i) {
    const double centered = static_cast<double>(x[i]) - mean;
    sum_squares += centered * centered;
  }
  const float inv_std = 1.0f / std::sqrt(
                                   static_cast<float>(sum_squares /
                                                      static_cast<double>(dim)) +
                                   eps);
  for (std::size_t i = 0; i < dim; ++i) {
    const double centered = static_cast<double>(x[i]) - mean;
    out[i] = static_cast<float>(centered * inv_std) * gamma[i] + beta[i];
  }
  return KernelStatus::kOk;
}

}  // namespace okaki::kernels