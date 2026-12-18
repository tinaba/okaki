// GEMM foundation seam (design §4.2, RT-BE-003/009/010): the vendor-neutral
// matrix-multiply surface and the algorithm-plan cache contract. Like
// seam.h, this header stays vendor-free: vendor handles and library types
// live behind IGemm inside the backend adapters, and the cache stores only
// opaque fixed-size plan payloads keyed by the full RT-BE-009 key.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace okaki::backend {

/// GEMM operand/output data types (vendor-neutral mirror of the supported
/// cuBLASLt data-type set; adapters map these to vendor enums).
enum class GemmDataType : std::uint8_t {
  kFp32 = 0,
  kFp16,
  kBf16,
};

/// Operation signature: transpose flags and matrix geometry of one GEMM.
struct GemmOpSignature {
  bool transpose_a = false;
  bool transpose_b = false;
  std::uint32_t m = 0;
  std::uint32_t n = 0;
  std::uint32_t k = 0;
  GemmDataType type_a = GemmDataType::kFp32;
  GemmDataType type_b = GemmDataType::kFp32;
  GemmDataType type_d = GemmDataType::kFp32;
  /// Compute/accumulator data type code (adapter-defined mapping).
  std::uint8_t compute_type = 0;
};

inline bool operator==(const GemmOpSignature& lhs, const GemmOpSignature& rhs) noexcept {
  return lhs.transpose_a == rhs.transpose_a && lhs.transpose_b == rhs.transpose_b &&
         lhs.m == rhs.m && lhs.n == rhs.n && lhs.k == rhs.k && lhs.type_a == rhs.type_a &&
         lhs.type_b == rhs.type_b && lhs.type_d == rhs.type_d &&
         lhs.compute_type == rhs.compute_type;
}

/// Matrix layout of one GEMM invocation. This foundation supports the
/// column-major default layout only; other layouts fail closed (kUnsupported)
/// rather than being reinterpreted.
struct GemmLayout {
  std::uint8_t layout = 0;  // 0 = column-major default
  std::int64_t leading_dim_a = 0;
  std::int64_t leading_dim_b = 0;
  std::int64_t leading_dim_d = 0;
  std::uint32_t batch_count = 1;
  std::int64_t stride_a = 0;
  std::int64_t stride_b = 0;
  std::int64_t stride_d = 0;
};

inline bool operator==(const GemmLayout& lhs, const GemmLayout& rhs) noexcept {
  return lhs.layout == rhs.layout && lhs.leading_dim_a == rhs.leading_dim_a &&
         lhs.leading_dim_b == rhs.leading_dim_b && lhs.leading_dim_d == rhs.leading_dim_d &&
         lhs.batch_count == rhs.batch_count && lhs.stride_a == rhs.stride_a &&
         lhs.stride_b == rhs.stride_b && lhs.stride_d == rhs.stride_d;
}

/// Full algorithm-selection cache key (RT-BE-009): the key must include GPU
/// UUID or architecture, driver version, runtime version, library version,
/// operation signature, data type, layout, and workspace limit. Plain-POD by
/// design so adapters can hash/compare it directly.
struct GemmKey {
  /// GPU identity: NVML UUID when available, else the compute-capability
  /// architecture string (e.g. "sm_86"). At least one must be non-empty.
  std::array<char, 64> gpu_uuid{};
  std::array<char, 32> gpu_arch{};
  std::array<char, 32> driver_version{};
  std::array<char, 32> runtime_version{};
  std::array<char, 32> library_version{};
  GemmOpSignature op{};
  GemmLayout layout{};
  /// Workspace byte limit in force for algorithm selection.
  std::size_t workspace_limit_bytes = 0;
  std::uint32_t device_index = 0;
};

/// Field-wise equality: padding-safe (memcmp over the struct is not
/// guaranteed because padding bytes may be indeterminate), and every
/// RT-BE-009 field participates, so two keys are equal only when the full
/// compatibility key matches (RT-BE-010).
inline bool operator==(const GemmKey& lhs, const GemmKey& rhs) noexcept {
  return lhs.gpu_uuid == rhs.gpu_uuid && lhs.gpu_arch == rhs.gpu_arch &&
         lhs.driver_version == rhs.driver_version && lhs.runtime_version == rhs.runtime_version &&
         lhs.library_version == rhs.library_version && lhs.op == rhs.op &&
         lhs.layout == rhs.layout && lhs.workspace_limit_bytes == rhs.workspace_limit_bytes &&
         lhs.device_index == rhs.device_index;
}

}  // namespace okaki::backend