// Shared outcome class for the kernel layer. Kernels never throw across the
// module boundary and never degrade silently: invalid input is reported as
// kInvalidArgument and the caller fails closed (design §2 fail-closed
// principle, applied inside the engine).
#pragma once

namespace okaki::kernels {

enum class KernelStatus {
  kOk = 0,
  /// A pointer was null, a parameter was out range, or the input violated
  /// the operation's precondition (e.g. a non-finite logit).
  kInvalidArgument,
};

}  // namespace okaki::kernels