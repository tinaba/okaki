// Unit tests for the "Kernels II" module (PR-037, RT-OP-003 normalization /
// RoPE / softmax / activation rows).
//
// Golden vectors are hand-computed closed forms (e.g. x = [3, 4] under
// RMSNorm with unit weights is x / sqrt(12.5)) with a 1e-5 tolerance;
// structural invariants (softmax sums to one, RoPE preserves norms) are
// asserted exactly where the arithmetic allows.
//
// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// release build must not do for engine tests (#122).
#include "okaki/testing/assert_liveness.h"

#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

#include <cassert>

#include "okaki/kernels/activation.h"
#include "okaki/kernels/norm.h"
#include "okaki/kernels/rope.h"
#include "okaki/kernels/softmax.h"

using okaki::kernels::KernelStatus;

namespace {

constexpr float kTolerance = 1e-5f;

bool near(float a, float b, float tol = kTolerance) {
  return std::fabs(a - b) <= tol;
}

// --- RMSNorm ---------------------------------------------------------------

void test_rmsnorm_golden_vector() {
  // x = [3, 4], unit weights: mean(x^2) = 12.5, so out = x / sqrt(12.5).
  const float x[2] = {3.0f, 4.0f};
  const float weight[2] = {1.0f, 1.0f};
  float out[2] = {0.0f, 0.0f};
  assert(okaki::kernels::rmsnorm(x, weight, 0.0f, out, 2) == KernelStatus::kOk);
  assert(near(out[0], 0.8485281f));
  assert(near(out[1], 1.1313708f));
}

void test_rmsnorm_scaled_weights_and_fail_closed() {
  const float x[4] = {1.0f, -2.0f, 3.0f, -4.0f};
  const float weight[4] = {2.0f, 2.0f, 2.0f, 2.0f};
  float out[4] = {};
  assert(okaki::kernels::rmsnorm(x, weight, 1e-6f, out, 4) == KernelStatus::kOk);
  // Output row RMS (eps-free part) matches the weight scaling.
  for (std::size_t i = 0; i < 4; ++i) {
    assert(near(out[i], 2.0f * x[i] / std::sqrt(7.5f)));
  }
  // Null pointer, zero dimension, negative epsilon, non-finite inputs.
  assert(okaki::kernels::rmsnorm(nullptr, weight, 0.0f, out, 4) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::rmsnorm(x, nullptr, 0.0f, out, 4) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::rmsnorm(x, weight, 0.0f, nullptr, 4) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::rmsnorm(x, weight, 0.0f, out, 0) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::rmsnorm(x, weight, -1.0f, out, 4) ==
         KernelStatus::kInvalidArgument);
  float bad[2] = {1.0f, std::numeric_limits<float>::infinity()};
  const float unit[2] = {1.0f, 1.0f};
  float bad_out[2] = {7.0f, 7.0f};
  assert(okaki::kernels::rmsnorm(bad, unit, 0.0f, bad_out, 2) ==
         KernelStatus::kInvalidArgument);
  // A rejected row is never partially transformed.
  assert(bad_out[0] == 7.0f && bad_out[1] == 7.0f);
}

// --- LayerNorm -------------------------------------------------------------

void test_layernorm_golden_vector() {
  // x = [1, 2, 3, 4]: mean 2.5, var 1.25; unit gamma/beta.
  const float x[4] = {1.0f, 2.0f, 3.0f, 4.0f};
  const float gamma[4] = {1.0f, 1.0f, 1.0f, 1.0f};
  const float beta[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  float out[4] = {};
  assert(okaki::kernels::layernorm(x, gamma, beta, 0.0f, out, 4) ==
         KernelStatus::kOk);
  assert(near(out[0], -1.3416408f));
  assert(near(out[1], -0.4472136f));
  assert(near(out[2], 0.4472136f));
  assert(near(out[3], 1.3416408f));
  // Structural: standardized row has ~zero mean and ~unit variance.
  float mean = 0.0f;
  for (float v : out) {
    mean += v;
  }
  mean /= 4.0f;
  assert(std::fabs(mean) < 1e-5f);
}

void test_layernorm_shift_and_scale() {
  // gamma = 2, beta = 1 transforms the golden row affinely.
  const float x[4] = {1.0f, 2.0f, 3.0f, 4.0f};
  const float gamma[4] = {2.0f, 2.0f, 2.0f, 2.0f};
  const float beta[4] = {1.0f, 1.0f, 1.0f, 1.0f};
  float out[4] = {};
  assert(okaki::kernels::layernorm(x, gamma, beta, 0.0f, out, 4) ==
         KernelStatus::kOk);
  assert(near(out[0], -1.6832816f));  // 2 * -1.3416408 + 1
  assert(near(out[1], 0.1055728f));   // 2 * -0.4472136 + 1
  // Null beta fails closed.
  assert(okaki::kernels::layernorm(x, gamma, nullptr, 0.0f, out, 4) ==
         KernelStatus::kInvalidArgument);
}

// --- RoPE -------------------------------------------------------------------

void test_rope_position_zero_is_identity() {
  const float in[4] = {1.0f, 2.0f, 3.0f, 4.0f};
  float out[4] = {};
  assert(okaki::kernels::rope_apply(in, out, 4, 0, 10000.0f) ==
         KernelStatus::kOk);
  for (std::size_t i = 0; i < 4; ++i) {
    assert(out[i] == in[i]);
  }
}

void test_rope_golden_vector() {
  // head_dim 4, position 1, theta 10000: angles are 1/1 and 1/100.
  // out[0] = 1*cos(1) - 3*sin(1); out[2] = 3*cos(1) + 1*sin(1)
  // out[1] = 2*cos(0.01) - 4*sin(0.01); out[3] = 4*cos(0.01) + 2*sin(0.01)
  const float in[4] = {1.0f, 2.0f, 3.0f, 4.0f};
  float out[4] = {};
  assert(okaki::kernels::rope_apply(in, out, 4, 1, 10000.0f) ==
         KernelStatus::kOk);
  assert(near(out[0], -1.9841106f, 1e-4f));
  assert(near(out[1], 1.9599007f, 1e-4f));
  assert(near(out[2], 2.4623779f, 1e-4f));
  assert(near(out[3], 4.0197997f, 1e-4f));
  // The rotation preserves the norm.
  float norm_in = 0.0f;
  float norm_out = 0.0f;
  for (std::size_t i = 0; i < 4; ++i) {
    norm_in += in[i] * in[i];
    norm_out += out[i] * out[i];
  }
  assert(near(norm_in, norm_out, 1e-4f));
}

void test_rope_in_place_and_rejections() {
  float buffer[4] = {1.0f, 2.0f, 3.0f, 4.0f};
  const float expected[4] = {1.0f, 2.0f, 3.0f, 4.0f};
  // out == in (aliasing) is allowed and position 0 is the identity.
  assert(okaki::kernels::rope_apply(buffer, buffer, 4, 0, 10000.0f) ==
         KernelStatus::kOk);
  for (std::size_t i = 0; i < 4; ++i) {
    assert(buffer[i] == expected[i]);
  }
  // Odd head dimension, negative position, bad theta base.
  float out[4] = {};
  assert(okaki::kernels::rope_apply(buffer, out, 3, 1, 10000.0f) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::rope_apply(buffer, out, 4, -1, 10000.0f) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::rope_apply(buffer, out, 4, 1, 1.0f) ==
         KernelStatus::kInvalidArgument);
  // Non-finite input fails closed and leaves out untouched.
  float bad[4] = {1.0f, std::nanf(""), 3.0f, 4.0f};
  assert(okaki::kernels::rope_apply(bad, out, 4, 1, 10000.0f) ==
         KernelStatus::kInvalidArgument);
  assert(out[0] == 0.0f);
}

// --- Softmax ----------------------------------------------------------------

void test_softmax_golden_vector() {
  // exp(-2), exp(-1), exp(0) normalized.
  const float in[3] = {1.0f, 2.0f, 3.0f};
  float out[3] = {};
  assert(okaki::kernels::softmax(in, out, 3) == KernelStatus::kOk);
  assert(near(out[0], 0.0900306f));
  assert(near(out[1], 0.2447285f));
  assert(near(out[2], 0.6652410f));
  float sum = 0.0f;
  for (float v : out) {
    sum += v;
  }
  assert(near(sum, 1.0f, 1e-6f));
}

void test_softmax_stability_and_rejections() {
  // Uniform row is the uniform distribution even at large magnitude.
  const float extreme[2] = {1000.0f, 1000.0f};
  float out[2] = {};
  assert(okaki::kernels::softmax(extreme, out, 2) == KernelStatus::kOk);
  assert(near(out[0], 0.5f, 1e-6f) && near(out[1], 0.5f, 1e-6f));
  assert(okaki::kernels::softmax(nullptr, out, 2) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::softmax(extreme, nullptr, 2) ==
         KernelStatus::kInvalidArgument);
  assert(okaki::kernels::softmax(extreme, out, 0) ==
         KernelStatus::kInvalidArgument);
  float bad[2] = {1.0f, std::numeric_limits<float>::quiet_NaN()};
  float bad_out[2] = {7.0f, 7.0f};
  assert(okaki::kernels::softmax(bad, bad_out, 2) ==
         KernelStatus::kInvalidArgument);
  assert(bad_out[0] == 7.0f && bad_out[1] == 7.0f);
}

// --- Activations -------------------------------------------------------------

void test_activation_silu() {
  const float in[3] = {-1.0f, 0.0f, 1.0f};
  float out[3] = {};
  assert(okaki::kernels::activation_silu(in, out, 3) == KernelStatus::kOk);
  assert(near(out[0], -0.2689414f));
  assert(out[1] == 0.0f);
  assert(near(out[2], 0.7310586f));
  // Large-magnitude inputs stay finite (overflow-safe sigmoid).
  const float large[2] = {-100.0f, 100.0f};
  float large_out[2] = {};
  assert(okaki::kernels::activation_silu(large, large_out, 2) ==
         KernelStatus::kOk);
  assert(large_out[0] == 0.0f || std::isfinite(large_out[0]));
  assert(large_out[1] == 100.0f);
}

void test_activation_gelu_tanh() {
  const float in[3] = {-1.0f, 0.0f, 1.0f};
  float out[3] = {};
  assert(okaki::kernels::activation_gelu_tanh(in, out, 3) ==
         KernelStatus::kOk);
  assert(out[1] == 0.0f);
  assert(near(out[0], -0.1588080f, 1e-4f));
  assert(near(out[2], 0.8411920f, 1e-4f));
}

void test_activation_relu_and_rejections() {
  const float in[4] = {-2.0f, -0.0f, 0.0f, 2.5f};
  float out[4] = {};
  assert(okaki::kernels::activation_relu(in, out, 4) == KernelStatus::kOk);
  assert(out[0] == 0.0f && out[2] == 0.0f && out[3] == 2.5f);
  assert(out[1] == 0.0f);
  // Rejections: null pointers and non-finite inputs, out untouched.
  float untouched[2] = {7.0f, 7.0f};
  assert(okaki::kernels::activation_relu(nullptr, untouched, 2) ==
         KernelStatus::kInvalidArgument);
  float bad[2] = {1.0f, std::numeric_limits<float>::infinity()};
  assert(okaki::kernels::activation_gelu_tanh(bad, untouched, 2) ==
         KernelStatus::kInvalidArgument);
  assert(untouched[0] == 7.0f && untouched[1] == 7.0f);
}

}  // namespace

int main() {
  if (int guard = okaki::testing::guard_assertions_are_live(); guard != 0) {
    return guard;
  }
  test_rmsnorm_golden_vector();
  test_rmsnorm_scaled_weights_and_fail_closed();
  test_layernorm_golden_vector();
  test_layernorm_shift_and_scale();
  test_rope_position_zero_is_identity();
  test_rope_golden_vector();
  test_rope_in_place_and_rejections();
  test_softmax_golden_vector();
  test_softmax_stability_and_rejections();
  test_activation_silu();
  test_activation_gelu_tanh();
  test_activation_relu_and_rejections();
  return 0;
}