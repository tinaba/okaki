#pragma once

#include <array>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace okaki::core {

// diag-routes (design §3.2, RT-OP-006): the operation classes the capability
// matrix tracks, in matrix order. Keep in sync with schema/capability/*.yaml
// (validated by scripts/validate_matrix.py); PR-036..PR-038 append rows to
// the matrix only by extending this list, never reordering it.
inline constexpr std::array<std::string_view, 12> kOperationClasses = {
    "gemm",
    "dequantization",
    "rmsnorm",
    "rope",
    "attention",
    "softmax",
    "activation",
    "kv_cache_read",
    "kv_cache_write",
    "logits_processing",
    "sampling",
    "tensor_transform",
};

// Route reported for operation classes with no registered implementation
// route. Matches the matrix's `pending-m5`/`pending-measurement` state; the
// engine never invents a route (fail closed on route reporting too).
inline constexpr std::string_view kPendingRoute = "pending";

// True when `operation` is a known operation class (exact match).
bool is_known_operation(std::string_view operation);

// Per-operation-class route reporter (RT-OP-006). Routes are registered once
// per backend initialization / model load — never from the generation hot
// path, so no per-token logging or per-token state changes exist. All reads
// are lock-guarded and return a deterministic, matrix-ordered snapshot.
class RouteReporter {
  public:
    // Register the selected implementation route for one operation class
    // (e.g. "cuda/cublaslt-gemm"). Returns false — without mutating state —
    // for an unknown operation class, so a typo can never enter diagnostics.
    bool set_route(std::string_view operation, std::string_view route);

    // Deterministic `"<operation>=<route>"` entries for every known operation
    // class, in kOperationClasses order; classes without a registered route
    // report `"<operation>=pending"`.
    std::vector<std::string> routes() const;

  private:
    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::string> routes_;
};

}  // namespace okaki::core