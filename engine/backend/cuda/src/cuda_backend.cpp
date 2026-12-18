// CUDA adapter seam implementation. The CUDA toolkit is optional: when it is
// absent (every developer host and the CI runner today) the adapter still
// compiles anywhere and the backend fails closed with SeamError::kUnsupported
// so nothing downstream can mistake a missing toolkit for a working device
// (fail-closed principle). The real runtime/cuBLASLt path lands in PR-035
// behind OKAKI_CUDA_BACKEND_ENABLED; the translation table below is already
// cross-checked against the vendor enum in toolkit-enabled builds.
#include "okaki/backend/cuda_backend.h"

#include <cstddef>
#include <memory>
#include <string>

#ifdef OKAKI_CUDA_BACKEND_ENABLED
#include <cuda_runtime_api.h>
#endif

namespace okaki::backend::cuda {
namespace {

// Stable CUDA runtime error ABI values (cudaError_t). Kept numeric here so
// the translation table compiles without the toolkit; toolkit-enabled builds
// static_assert each anchor against the real enum below.
constexpr int k_cuda_success = 0;
constexpr int k_cuda_error_invalid_value = 1;
constexpr int k_cuda_error_memory_allocation = 2;
constexpr int k_cuda_error_initialization_error = 3;
constexpr int k_cuda_error_cudart_unloading = 4;
constexpr int k_cuda_error_invalid_configuration = 9;
constexpr int k_cuda_error_invalid_pitch_value = 12;
constexpr int k_cuda_error_invalid_device_pointer = 17;
constexpr int k_cuda_error_invalid_memcpy_direction = 21;
constexpr int k_cuda_error_stub_library = 34;
constexpr int k_cuda_error_insufficient_driver = 35;
constexpr int k_cuda_error_call_requires_newer_driver = 36;
constexpr int k_cuda_error_devices_unavailable = 46;
constexpr int k_cuda_error_missing_configuration = 52;
constexpr int k_cuda_error_invalid_device_function = 98;
constexpr int k_cuda_error_no_device = 100;
constexpr int k_cuda_error_invalid_device = 101;
constexpr int k_cuda_error_invalid_ptx = 218;
constexpr int k_cuda_error_unsupported_ptx_version = 222;
constexpr int k_cuda_error_invalid_resource_handle = 400;
constexpr int k_cuda_error_illegal_state = 401;
constexpr int k_cuda_error_set_on_active_process = 708;
constexpr int k_cuda_error_context_is_destroyed = 709;
constexpr int k_cuda_error_not_permitted = 800;
constexpr int k_cuda_error_not_supported = 801;
constexpr int k_cuda_error_unknown = 999;

#ifdef OKAKI_CUDA_BACKEND_ENABLED
// The vendor enum is the source of truth: any drift fails the build here.
static_assert(static_cast<int>(cudaSuccess) == k_cuda_success);
static_assert(static_cast<int>(cudaErrorInvalidValue) == k_cuda_error_invalid_value);
static_assert(static_cast<int>(cudaErrorMemoryAllocation) == k_cuda_error_memory_allocation);
static_assert(static_cast<int>(cudaErrorInitializationError) == k_cuda_error_initialization_error);
static_assert(static_cast<int>(cudaErrorNoDevice) == k_cuda_error_no_device);
static_assert(static_cast<int>(cudaErrorInvalidDevice) == k_cuda_error_invalid_device);
static_assert(static_cast<int>(cudaErrorInsufficientDriver) == k_cuda_error_insufficient_driver);
static_assert(static_cast<int>(cudaErrorNotSupported) == k_cuda_error_not_supported);
static_assert(static_cast<int>(cudaErrorUnknown) == k_cuda_error_unknown);
#endif

}  // namespace

SeamError translate_cuda_status(int cuda_status) noexcept {
  switch (cuda_status) {
    case k_cuda_success:
      return SeamError::kOk;
    case k_cuda_error_invalid_value:
    case k_cuda_error_invalid_configuration:
    case k_cuda_error_invalid_pitch_value:
    case k_cuda_error_invalid_device_pointer:
    case k_cuda_error_invalid_memcpy_direction:
    case k_cuda_error_invalid_device:
    case k_cuda_error_invalid_resource_handle:
      return SeamError::kInvalidArgument;
    case k_cuda_error_initialization_error:
    case k_cuda_error_missing_configuration:
      return SeamError::kNotInitialized;
    case k_cuda_error_cudart_unloading:
    case k_cuda_error_illegal_state:
    case k_cuda_error_set_on_active_process:
    case k_cuda_error_context_is_destroyed:
      return SeamError::kInvalidState;
    case k_cuda_error_memory_allocation:
      return SeamError::kOutOfMemory;
    case k_cuda_error_stub_library:
    case k_cuda_error_insufficient_driver:
    case k_cuda_error_call_requires_newer_driver:
    case k_cuda_error_devices_unavailable:
    case k_cuda_error_invalid_device_function:
    case k_cuda_error_no_device:
    case k_cuda_error_invalid_ptx:
    case k_cuda_error_unsupported_ptx_version:
    case k_cuda_error_not_permitted:
    case k_cuda_error_not_supported:
      return SeamError::kUnsupported;
    case k_cuda_error_unknown:
      [[fallthrough]];
    default:
      break;
  }
  return SeamError::kInternal;
}

bool cuda_backend_toolkit_available() noexcept {
#ifdef OKAKI_CUDA_BACKEND_ENABLED
  return true;
#else
  return false;
#endif
}

namespace {
// Fail-closed stub: every operation reports kUnsupported. PR-035 replaces
// this with the real runtime backend; until it lands, even a toolkit-enabled
// build reports kUnsupported rather than pretending to serve device work.
class StubCudaBackend final : public IBackend {
 public:
  SeamError initialize() noexcept override { return SeamError::kUnsupported; }
  std::size_t device_count() const noexcept override { return 0; }
  SeamError device_name(std::size_t, std::string&) const noexcept override {
    return SeamError::kUnsupported;
  }
  SeamError allocate_device(std::size_t, std::size_t, std::unique_ptr<IDeviceBuffer>&) noexcept override {
    return SeamError::kUnsupported;
  }
  SeamError free_device(std::unique_ptr<IDeviceBuffer>&) noexcept override {
    return SeamError::kUnsupported;
  }
  SeamError allocate_pinned(std::size_t, std::unique_ptr<IPinnedBuffer>&) noexcept override {
    return SeamError::kUnsupported;
  }
  SeamError free_pinned(std::unique_ptr<IPinnedBuffer>&) noexcept override {
    return SeamError::kUnsupported;
  }
  SeamError create_stream(std::unique_ptr<IStream>&) noexcept override {
    return SeamError::kUnsupported;
  }
  SeamError create_event(std::unique_ptr<IEvent>&) noexcept override {
    return SeamError::kUnsupported;
  }
  SeamError synchronize() noexcept override { return SeamError::kUnsupported; }
};
}  // namespace

std::unique_ptr<IBackend> create_cuda_backend() noexcept {
  // PR-035 wires the real CUDA runtime backend here. Until it lands, every
  // build reports kUnsupported through the fail-closed stub.
  return std::make_unique<StubCudaBackend>();
}

}  // namespace okaki::backend::cuda