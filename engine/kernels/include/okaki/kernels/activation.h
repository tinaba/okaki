// Activation kernels (PR-037 "Kernels II", design §4.1; RT-OP-003 coverage
// "activation"). Portable scalar reference implementations whose semantics
// the CUDA bodies must match.
//
// sigmoid and exp use overflow-safe branches so large-magnitude inputs stay
// finite; non-finite inputs still fail closed (fail-fast beats silent
// garbage propagation into the logits path).
#pragma once

#include <cstddef>

#include "okaki/kernels/status.h"

namespace okaki::kernels {

/// out[i] = in[i] * sigmoid(in[i]) (SiLU / Swish).
KernelStatus activation_silu(const float* in, float* out, std::size_t count);

/// GELU with the tanh approximation used by the GGUF-exported Llama-family
/// graphs: 0.5 * x * (1 + tanh(sqrt(2/pi) * (x + 0.044715 * x^3))).
KernelStatus activation_gelu_tanh(const float* in, float* out,
                                  std::size_t count);

/// out[i] = max(0, in[i]).
KernelStatus activation_relu(const float* in, float* out, std::size_t count);

}  // namespace okaki::kernels