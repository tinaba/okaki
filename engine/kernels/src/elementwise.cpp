#include "okaki/kernels/elementwise.h"

#include <cstdint>

namespace okaki::kernels {
namespace {

enum class BinaryOp : std::uint8_t { kAdd, kMul };

KernelStatus run_binary(const float* lhs, const float* rhs, float* out,
                        std::size_t count, BinaryOp op) {
  if (lhs == nullptr || rhs == nullptr || out == nullptr) {
    return KernelStatus::kInvalidArgument;
  }
  for (std::size_t i = 0; i < count; ++i) {
    out[i] = (op == BinaryOp::kAdd) ? (lhs[i] + rhs[i]) : (lhs[i] * rhs[i]);
  }
  return KernelStatus::kOk;
}

}  // namespace

KernelStatus elementwise_add(const float* lhs, const float* rhs, float* out,
                             std::size_t count) {
  return run_binary(lhs, rhs, out, count, BinaryOp::kAdd);
}

KernelStatus elementwise_mul(const float* lhs, const float* rhs, float* out,
                             std::size_t count) {
  return run_binary(lhs, rhs, out, count, BinaryOp::kMul);
}

KernelStatus elementwise_scale(const float* lhs, float factor, float* out,
                               std::size_t count) {
  if (lhs == nullptr || out == nullptr) {
    return KernelStatus::kInvalidArgument;
  }
  for (std::size_t i = 0; i < count; ++i) {
    out[i] = lhs[i] * factor;
  }
  return KernelStatus::kOk;
}

}  // namespace okaki::kernels