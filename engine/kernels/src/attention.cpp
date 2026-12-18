#include "okaki/kernels/attention.h"

#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace okaki::kernels {

KernelStatus attention_single_head(const float* query, const KVCacheView& cache,
                                   std::size_t head, std::size_t num_tokens,
                                   float* out) {
  if (query == nullptr || out == nullptr) {
    return KernelStatus::kInvalidArgument;
  }
  if (cache.keys == nullptr || cache.values == nullptr) {
    return KernelStatus::kInvalidArgument;
  }
  if (cache.num_heads == 0 || cache.max_tokens == 0 || cache.head_dim == 0) {
    return KernelStatus::kInvalidArgument;
  }
  if (head >= cache.num_heads || num_tokens == 0 ||
      num_tokens > cache.max_tokens) {
    return KernelStatus::kInvalidArgument;
  }
  const std::size_t dim = cache.head_dim;
  for (std::size_t d = 0; d < dim; ++d) {
    if (!std::isfinite(query[d])) {
      return KernelStatus::kInvalidArgument;
    }
  }
  const std::size_t base = head * cache.max_tokens * dim;

  // Scores in double precision; validate every cached row before use.
  std::vector<double> scores(num_tokens);
  double max_score = -std::numeric_limits<double>::infinity();
  for (std::size_t i = 0; i < num_tokens; ++i) {
    const std::size_t row = base + i * dim;
    for (std::size_t d = 0; d < dim; ++d) {
      if (!std::isfinite(cache.keys[row + d]) ||
          !std::isfinite(cache.values[row + d])) {
        return KernelStatus::kInvalidArgument;
      }
    }
    double dot = 0.0;
    for (std::size_t d = 0; d < dim; ++d) {
      dot += static_cast<double>(query[d]) *
             static_cast<double>(cache.keys[row + d]);
    }
    scores[i] = dot / std::sqrt(static_cast<double>(dim));
    if (scores[i] > max_score) {
      max_score = scores[i];
    }
  }

  // Max-subtracted softmax in double precision.
  double sum_exp = 0.0;
  for (std::size_t i = 0; i < num_tokens; ++i) {
    scores[i] = std::exp(scores[i] - max_score);
    sum_exp += scores[i];
  }
  const double inv_sum = 1.0 / sum_exp;

  // Weighted sum of values, accumulated in double precision.
  std::vector<double> acc(dim, 0.0);
  for (std::size_t i = 0; i < num_tokens; ++i) {
    const double p = scores[i] * inv_sum;
    const std::size_t row = base + i * dim;
    for (std::size_t d = 0; d < dim; ++d) {
      acc[d] += p * static_cast<double>(cache.values[row + d]);
    }
  }
  for (std::size_t d = 0; d < dim; ++d) {
    out[d] = static_cast<float>(acc[d]);
  }
  return KernelStatus::kOk;
}

}  // namespace okaki::kernels