// CUDA adapter seam implementation. The CUDA toolkit is optional: when it is
// absent (every developer host and the CI runner today) the adapter still
// compiles anywhere and the backend fails closed with SeamError::kUnsupported
// so nothing downstream can mistake a missing toolkit for a working device
// (fail-closed principle). With a toolkit present (OKAKI_CUDA_BACKEND_ENABLED,
// set by CMake via CUDAToolkit detection) the adapter serves the real runtime
// lifecycle plus the cuBLASLt GEMM foundation with the RT-BE-009 algorithm
// cache (design §4.2, §11 bounded plan map). The translation table below is
// cross-checked against the vendor enums in toolkit-enabled builds.
#include "okaki/backend/cuda_backend.h"

#include <cstddef>
#include <memory>
#include <string>

#include "okaki/backend/gemm.h"
#include "okaki/backend/gemm_cache.h"

#ifdef OKAKI_CUDA_BACKEND_ENABLED
#include <cublasLt.h>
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

// cuBLASLt status ABI anchors (cublasStatus_t), translated the same way.
constexpr int k_cublas_status_success = 0;
constexpr int k_cublas_status_not_initialized = 1;
constexpr int k_cublas_status_alloc_failed = 3;
constexpr int k_cublas_status_invalid_value = 7;
constexpr int k_cublas_status_arch_mismatch = 8;
constexpr int k_cublas_status_mapping_error = 11;
constexpr int k_cublas_status_execution_failed = 13;
constexpr int k_cublas_status_internal_error = 14;
constexpr int k_cublas_status_not_supported = 15;
constexpr int k_cublas_status_license_error = 16;

static_assert(static_cast<int>(CUBLAS_STATUS_SUCCESS) == k_cublas_status_success);
static_assert(static_cast<int>(CUBLAS_STATUS_NOT_INITIALIZED) == k_cublas_status_not_initialized);
static_assert(static_cast<int>(CUBLAS_STATUS_ALLOC_FAILED) == k_cublas_status_alloc_failed);
static_assert(static_cast<int>(CUBLAS_STATUS_INVALID_VALUE) == k_cublas_status_invalid_value);
static_assert(static_cast<int>(CUBLAS_STATUS_ARCH_MISMATCH) == k_cublas_status_arch_mismatch);
static_assert(static_cast<int>(CUBLAS_STATUS_EXECUTION_FAILED) == k_cublas_status_execution_failed);
static_assert(static_cast<int>(CUBLAS_STATUS_INTERNAL_ERROR) == k_cublas_status_internal_error);
static_assert(static_cast<int>(CUBLAS_STATUS_NOT_SUPPORTED) == k_cublas_status_not_supported);

SeamError translate_cublas_status(int status) noexcept {
  switch (status) {
    case k_cublas_status_success:
      return SeamError::kOk;
    case k_cublas_status_not_initialized:
      return SeamError::kNotInitialized;
    case k_cublas_status_alloc_failed:
      return SeamError::kOutOfMemory;
    case k_cublas_status_invalid_value:
      return SeamError::kInvalidArgument;
    case k_cublas_status_arch_mismatch:
    case k_cublas_status_mapping_error:
    case k_cublas_status_execution_failed:
    case k_cublas_status_not_supported:
    case k_cublas_status_license_error:
      return SeamError::kUnsupported;
    case k_cublas_status_internal_error:
      break;
    default:
      break;
  }
  return SeamError::kInternal;
}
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
    // k_cuda_error_unknown falls through to the default arm on purpose.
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
#ifdef OKAKI_CUDA_BACKEND_ENABLED
// ---------------------------------------------------------------------------
// Real runtime backend (toolkit-enabled builds): the minimal device lifecycle
// plus the cuBLASLt GEMM foundation. Vendor types stop here (ARC-003).
// ---------------------------------------------------------------------------

class CudaDeviceBuffer final : public IDeviceBuffer {
 public:
  CudaDeviceBuffer(void* ptr, std::size_t size, std::size_t device_index) noexcept
      : ptr_(ptr), size_(size), device_index_(device_index) {}
  ~CudaDeviceBuffer() override {
    if (ptr_ != nullptr) cudaFree(ptr_);  // best effort at teardown
  }
  CudaDeviceBuffer(const CudaDeviceBuffer&) = delete;
  CudaDeviceBuffer& operator=(const CudaDeviceBuffer&) = delete;

  void* data() const noexcept override { return ptr_; }
  std::size_t size_bytes() const noexcept override { return size_; }
  std::size_t device_index() const noexcept override { return device_index_; }

 private:
  void* ptr_;
  std::size_t size_;
  std::size_t device_index_;
};

class CudaPinnedBuffer final : public IPinnedBuffer {
 public:
  CudaPinnedBuffer(void* ptr, std::size_t size) noexcept : ptr_(ptr), size_(size) {}
  ~CudaPinnedBuffer() override {
    if (ptr_ != nullptr) cudaFreeHost(ptr_);
  }
  CudaPinnedBuffer(const CudaPinnedBuffer&) = delete;
  CudaPinnedBuffer& operator=(const CudaPinnedBuffer&) = delete;

  void* data() const noexcept override { return ptr_; }
  std::size_t size_bytes() const noexcept override { return size_; }

 private:
  void* ptr_;
  std::size_t size_;
};

class CudaStream final : public IStream {
 public:
  explicit CudaStream(cudaStream_t stream) noexcept : stream_(stream) {}
  ~CudaStream() override {
    if (stream_ != nullptr) cudaStreamDestroy(stream_);
  }
  CudaStream(const CudaStream&) = delete;
  CudaStream& operator=(const CudaStream&) = delete;

  SeamError synchronize() noexcept override {
    return translate_cuda_status(static_cast<int>(cudaStreamSynchronize(stream_)));
  }

  cudaStream_t handle() const noexcept { return stream_; }

 private:
  cudaStream_t stream_;
};

class CudaEvent final : public IEvent {
 public:
  explicit CudaEvent(cudaEvent_t event) noexcept : event_(event) {}
  ~CudaEvent() override {
    if (event_ != nullptr) cudaEventDestroy(event_);
  }
  CudaEvent(const CudaEvent&) = delete;
  CudaEvent& operator=(const CudaEvent&) = delete;

  SeamError record(IStream& stream) noexcept override {
    auto* cuda_stream = dynamic_cast<CudaStream*>(&stream);
    if (cuda_stream == nullptr) return SeamError::kInvalidArgument;
    return translate_cuda_status(static_cast<int>(cudaEventRecord(event_, cuda_stream->handle())));
  }
  SeamError synchronize() noexcept override {
    return translate_cuda_status(static_cast<int>(cudaEventSynchronize(event_)));
  }

 private:
  cudaEvent_t event_;
};

/// Copy a NUL-terminated string into a fixed-capacity char buffer, always
/// NUL-terminating (version strings are far shorter than the field widths).
void copy_field(char* dst, std::size_t cap, const std::string& src) noexcept {
  std::size_t i = 0;
  for (; i + 1 < cap && src[i] != '\0'; ++i) dst[i] = src[i];
  dst[i] = '\0';
}

/// cuBLASLt GEMM (RT-BE-003) with the bounded RT-BE-009 algorithm cache
/// (design §11). Algorithm plans are stored as opaque 64-byte payloads (the
/// exact size of cublasLtMatmulAlgo_t, asserted below); the environment half
/// of the key (GPU architecture, driver/runtime/library versions) is stamped
/// by the adapter before any cache lookup, so callers never need vendor
/// knowledge and a cached plan can never leak across GPUs, driver updates, or
/// library versions (RT-BE-009/010).
class CudaGemm final : public IGemm {
 public:
  CudaGemm() noexcept = default;
  ~CudaGemm() override {
    if (lt_ != nullptr) cublasLtDestroy(lt_);
  }
  CudaGemm(const CudaGemm&) = delete;
  CudaGemm& operator=(const CudaGemm&) = delete;

  SeamError matmul(const GemmKey& caller_key, const void* a, const void* b, void* d,
                   IStream& stream) noexcept override {
    static_assert(sizeof(cublasLtMatmulAlgo_t) == sizeof(GemmPlan),
                  "GemmPlan must hold a full cublasLtMatmulAlgo_t");
    if (a == nullptr || b == nullptr || d == nullptr) return SeamError::kInvalidArgument;
    auto* cuda_stream = dynamic_cast<CudaStream*>(&stream);
    if (cuda_stream == nullptr) return SeamError::kInvalidArgument;

    const SeamError ready = ensure_handle();
    if (ready != SeamError::kOk) return ready;

    GemmKey key = caller_key;
    const SeamError stamped = stamp_environment(key);
    if (stamped != SeamError::kOk) return stamped;

    GemmPlan plan{};
    auto cached = cache_.find(key);
    if (cached) {
      plan = *cached;
    } else {
      const SeamError selected = select_algorithm(key, plan);
      if (selected != SeamError::kOk) return selected;
    }

    return run_matmul(key, plan, a, b, d, cuda_stream->handle());
  }

 private:
  SeamError ensure_handle() noexcept {
    if (lt_ != nullptr) return SeamError::kOk;
    return translate_cublas_status(cublasLtCreate(&lt_));
  }

  /// Fill the RT-BE-009 environment fields from the live device/driver.
  SeamError stamp_environment(GemmKey& key) noexcept {
    if (env_stamped_) return SeamError::kOk;
    cudaDeviceProp prop{};
    const int status = cudaGetDeviceProperties(&prop, static_cast<int>(key.device_index));
    if (status != cudaSuccess) return translate_cuda_status(static_cast<int>(status));

    copy_field(key.gpu_arch.data(), key.gpu_arch.size(),
               "sm_" + std::to_string(prop.major) + "." + std::to_string(prop.minor));
    int driver = 0;
    const int dstat = cudaDriverGetVersion(&driver);
    if (dstat != cudaSuccess) return translate_cuda_status(static_cast<int>(dstat));
    copy_field(key.driver_version.data(), key.driver_version.size(), std::to_string(driver));
    copy_field(key.runtime_version.data(), key.runtime_version.size(),
               std::to_string(CUDART_VERSION));
    copy_field(key.library_version.data(), key.library_version.size(),
               std::to_string(cublasLtGetVersion()));
    env_stamped_ = true;
    return SeamError::kOk;
  }

  static cudaDataType_t to_cuda_type(GemmDataType type) noexcept {
    switch (type) {
      case GemmDataType::kFp32:
        return CUDA_R_32F;
      case GemmDataType::kFp16:
        return CUDA_R_16F;
      case GemmDataType::kBf16:
        return CUDA_R_16BF;
    }
    return CUDA_R_32F;
  }

  static cublasComputeType_t to_compute_type(const GemmOpSignature& op) noexcept {
    switch (op.compute_type) {
      case 0:
        return CUBLAS_COMPUTE_32F;
      case 1:
        return CUBLAS_COMPUTE_32F_FAST_16F;
      case 2:
        return CUBLAS_COMPUTE_32F_FAST_TF32;
      default:
        return CUBLAS_COMPUTE_32F;
    }
  }

  /// Shared descriptor build: op desc + the three matrix layouts. Stored
  /// shapes account for transposes: op(A) is m x k, op(B) is k x n.
  SeamError build_descriptors(const GemmKey& key, cublasLtMatmulDesc_t& op_desc,
                              cublasLtMatrixLayout_t& layout_a, cublasLtMatrixLayout_t& layout_b,
                              cublasLtMatrixLayout_t& layout_d) const noexcept {
    const auto& op = key.op;
    int status = cublasLtMatmulDescCreate(&op_desc, to_compute_type(op), CUDA_R_32F);
    if (status != CUBLAS_STATUS_SUCCESS) return translate_cublas_status(status);
    const cublasOperation_t trans_a = op.transpose_a ? CUBLAS_OP_T : CUBLAS_OP_N;
    const cublasOperation_t trans_b = op.transpose_b ? CUBLAS_OP_T : CUBLAS_OP_N;
    status = cublasLtMatmulDescSetAttribute(op_desc, CUBLASLT_MATMUL_DESC_TRANSA, &trans_a,
                                            sizeof(trans_a));
    if (status == CUBLAS_STATUS_SUCCESS) {
      status = cublasLtMatmulDescSetAttribute(op_desc, CUBLASLT_MATMUL_DESC_TRANSB, &trans_b,
                                              sizeof(trans_b));
    }
    if (status == CUBLAS_STATUS_SUCCESS) {
      const std::uint64_t rows_a = op.transpose_a ? op.k : op.m;
      const std::uint64_t cols_a = op.transpose_a ? op.m : op.k;
      const std::uint64_t rows_b = op.transpose_b ? op.n : op.k;
      const std::uint64_t cols_b = op.transpose_b ? op.k : op.n;
      status = cublasLtMatrixLayoutCreate(&layout_a, to_cuda_type(op.type_a), rows_a, cols_a,
                                          key.layout.leading_dim_a);
    }
    if (status == CUBLAS_STATUS_SUCCESS) {
      status = cublasLtMatrixLayoutCreate(&layout_b, to_cuda_type(op.type_b),
                                          op.transpose_b ? op.n : op.k,
                                          op.transpose_b ? op.k : op.n,
                                          key.layout.leading_dim_b);
    }
    if (status == CUBLAS_STATUS_SUCCESS) {
      status = cublasLtMatrixLayoutCreate(&layout_d, to_cuda_type(op.type_d), op.m, op.n,
                                          key.layout.leading_dim_d);
    }
    if (status != CUBLAS_STATUS_SUCCESS) {
      destroy_descriptors(op_desc, layout_a, layout_b, layout_d);
      return translate_cublas_status(status);
    }
    return SeamError::kOk;
  }

  static void destroy_descriptors(cublasLtMatmulDesc_t op_desc, cublasLtMatrixLayout_t layout_a,
                                  cublasLtMatrixLayout_t layout_b,
                                  cublasLtMatrixLayout_t layout_d) noexcept {
    if (layout_a != nullptr) cublasLtMatrixLayoutDestroy(layout_a);
    if (layout_b != nullptr) cublasLtMatrixLayoutDestroy(layout_b);
    if (layout_d != nullptr) cublasLtMatrixLayoutDestroy(layout_d);
    if (op_desc != nullptr) cublasLtMatmulDescDestroy(op_desc);
  }

  /// Heuristic algorithm selection for one stamped key; stores the opaque
  /// plan in the bounded cache (RT-BE-009/010).
  SeamError select_algorithm(const GemmKey& key, GemmPlan& plan_out) noexcept {
    cublasLtMatmulDesc_t op_desc = nullptr;
    cublasLtMatrixLayout_t layout_a = nullptr;
    cublasLtMatrixLayout_t layout_b = nullptr;
    cublasLtMatrixLayout_t layout_d = nullptr;
    cublasLtMatmulPreference_t pref = nullptr;

    const SeamError built = build_descriptors(key, op_desc, layout_a, layout_b, layout_d);
    if (built != SeamError::kOk) return built;

    int status = cublasLtMatmulPreferenceCreate(&pref);
    if (status == CUBLAS_STATUS_SUCCESS) {
      const std::size_t workspace = key.workspace_limit_bytes;
      status = cublasLtMatmulPreferenceSetAttribute(pref, CUBLASLT_MATMUL_PREF_MAX_WORKSPACE_BYTES,
                                                    &workspace, sizeof(workspace));
    }
    cublasLtMatmulHeuristicResult_t results[1] = {};
    int returned = 0;
    if (status == CUBLAS_STATUS_SUCCESS) {
      status = cublasLtMatmulAlgoGetHeuristic(lt_, op_desc, layout_a, layout_b, layout_d, layout_d,
                                              pref, 1, results, &returned);
    }
    if (pref != nullptr) cublasLtMatmulPreferenceDestroy(pref);
    destroy_descriptors(op_desc, layout_a, layout_b, layout_d);
    if (status != CUBLAS_STATUS_SUCCESS) return translate_cublas_status(status);
    if (returned <= 0 || results[0].state != CUBLAS_STATUS_SUCCESS) {
      // Fail closed: no algorithm under this key/workspace means no plan.
      return SeamError::kUnsupported;
    }

    // cublasLtMatmulAlgo_t is 8 x 64-bit; the size static_assert in matmul()
    // guarantees the fixed-size payload holds it exactly.
    const auto* src = reinterpret_cast<const std::uint64_t*>(&results[0].algo);
    auto* dst = reinterpret_cast<std::uint64_t*>(plan_out.data());
    for (std::size_t i = 0; i < sizeof(GemmPlan) / sizeof(std::uint64_t); ++i) dst[i] = src[i];

    return cache_.insert(key, plan_out);
  }

  SeamError run_matmul(const GemmKey& key, const GemmPlan& plan, const void* a, const void* b,
                       void* d, cudaStream_t stream) noexcept {
    void* workspace = nullptr;
    std::size_t workspace_size = 0;
    if (key.workspace_limit_bytes > 0) {
      const int alloc = cudaMalloc(&workspace, key.workspace_limit_bytes);
      if (alloc != cudaSuccess) return translate_cuda_status(static_cast<int>(alloc));
      workspace_size = key.workspace_limit_bytes;
    }

    cublasLtMatmulDesc_t op_desc = nullptr;
    cublasLtMatrixLayout_t layout_a = nullptr;
    cublasLtMatrixLayout_t layout_b = nullptr;
    cublasLtMatrixLayout_t layout_d = nullptr;
    const SeamError built = build_descriptors(key, op_desc, layout_a, layout_b, layout_d);
    if (built != SeamError::kOk) {
      if (workspace != nullptr) cudaFree(workspace);
      return built;
    }

    cublasLtMatmulAlgo_t algo{};
    const auto* src = reinterpret_cast<const std::uint64_t*>(plan.data());
    auto* dst = reinterpret_cast<std::uint64_t*>(&algo);
    for (std::size_t i = 0; i < sizeof(GemmPlan) / sizeof(std::uint64_t); ++i) dst[i] = src[i];

    const float alpha = 1.0f;
    const float beta = 0.0f;
    const int status = cublasLtMatmul(lt_, op_desc, &alpha, a, layout_a, b, layout_b, &beta, d,
                                      layout_d, d, layout_d, &algo, workspace, workspace_size,
                                      stream);
    destroy_descriptors(op_desc, layout_a, layout_b, layout_d);
    if (workspace != nullptr) cudaFree(workspace);
    return translate_cublas_status(status);
  }

  cublasLtHandle_t lt_ = nullptr;
  GemmAlgorithmCache cache_ = GemmAlgorithmCache(32);
  bool env_stamped_ = false;
};

class CudaBackend final : public IBackend {
 public:
  SeamError initialize() noexcept override {
    // Forcibly create the primary context; fails closed without a driver.
    const int status = cudaFree(0);
    if (status != cudaSuccess) return translate_cuda_status(static_cast<int>(status));
    initialized_ = true;
    return SeamError::kOk;
  }

  std::size_t device_count() const noexcept override {
    int count = 0;
    if (cudaGetDeviceCount(&count) != cudaSuccess || count < 0) return 0;
    return static_cast<std::size_t>(count);
  }

  SeamError device_name(std::size_t index, std::string& name_out) const noexcept override {
    if (!initialized_) return SeamError::kNotInitialized;
    cudaDeviceProp prop{};
    const int status = cudaGetDeviceProperties(&prop, static_cast<int>(index));
    if (status != cudaSuccess) return translate_cuda_status(static_cast<int>(status));
    name_out = prop.name;
    return SeamError::kOk;
  }

  SeamError allocate_device(std::size_t device_index, std::size_t bytes,
                            std::unique_ptr<IDeviceBuffer>& out) noexcept override {
    if (!initialized_) return SeamError::kNotInitialized;
    if (bytes == 0) return SeamError::kInvalidArgument;
    void* ptr = nullptr;
    const int status = cudaMalloc(&ptr, bytes);
    if (status != cudaSuccess) return translate_cuda_status(static_cast<int>(status));
    out.reset(new (std::nothrow) CudaDeviceBuffer(ptr, bytes, device_index));
    if (!out) {
      cudaFree(ptr);
      return SeamError::kOutOfMemory;
    }
    return SeamError::kOk;
  }

  SeamError free_device(std::unique_ptr<IDeviceBuffer>& buffer) noexcept override {
    if (!buffer) return SeamError::kInvalidArgument;
    buffer.reset();  // destructor frees the device allocation
    return SeamError::kOk;
  }

  SeamError allocate_pinned(std::size_t bytes, std::unique_ptr<IPinnedBuffer>& out) noexcept override {
    if (!initialized_) return SeamError::kNotInitialized;
    if (bytes == 0) return SeamError::kInvalidArgument;
    void* ptr = nullptr;
    const int status = cudaMallocHost(&ptr, bytes);
    if (status != cudaSuccess) return translate_cuda_status(static_cast<int>(status));
    out.reset(new (std::nothrow) CudaPinnedBuffer(ptr, bytes));
    if (!out) {
      cudaFreeHost(ptr);
      return SeamError::kOutOfMemory;
    }
    return SeamError::kOk;
  }

  SeamError free_pinned(std::unique_ptr<IPinnedBuffer>& buffer) noexcept override {
    if (!buffer) return SeamError::kInvalidArgument;
    buffer.reset();
    return SeamError::kOk;
  }

  SeamError create_stream(std::unique_ptr<IStream>& out) noexcept override {
    if (!initialized_) return SeamError::kNotInitialized;
    cudaStream_t stream = nullptr;
    const int status = cudaStreamCreate(&stream);
    if (status != cudaSuccess) return translate_cuda_status(static_cast<int>(status));
    out.reset(new (std::nothrow) CudaStream(stream));
    if (!out) {
      cudaStreamDestroy(stream);
      return SeamError::kOutOfMemory;
    }
    return SeamError::kOk;
  }

  SeamError create_event(std::unique_ptr<IEvent>& out) noexcept override {
    if (!initialized_) return SeamError::kNotInitialized;
    cudaEvent_t event = nullptr;
    const int status = cudaEventCreateWithFlags(&event, cudaEventDisableTiming);
    if (status != cudaSuccess) return translate_cuda_status(static_cast<int>(status));
    out.reset(new (std::nothrow) CudaEvent(event));
    if (!out) {
      cudaEventDestroy(event);
      return SeamError::kOutOfMemory;
    }
    return SeamError::kOk;
  }

  SeamError copy_host_to_device(const void* src, std::size_t bytes,
                                IDeviceBuffer& dst, std::size_t dst_offset) noexcept override {
    if (!initialized_) return SeamError::kNotInitialized;
    if (src == nullptr || bytes == 0 || dst_offset > dst.size_bytes() ||
        bytes > dst.size_bytes() - dst_offset) {
      return SeamError::kInvalidArgument;
    }
    void* dst_ptr = static_cast<std::uint8_t*>(dst.data()) + dst_offset;
    const int status = cudaMemcpy(dst_ptr, src, bytes, cudaMemcpyHostToDevice);
    if (status != cudaSuccess) return translate_cuda_status(static_cast<int>(status));
    // cudaMemcpy from pageable host memory may return once the bytes are
    // staged while the DMA to device memory is still in flight. The seam
    // contract promises the copy is complete on return, and the copy is
    // issued on the legacy default stream, so synchronizing that stream
    // here waits for the transfer to land before the loader exposes the
    // buffer to consumers.
    return translate_cuda_status(static_cast<int>(cudaStreamSynchronize(nullptr)));
  }

  SeamError synchronize() noexcept override {
    return translate_cuda_status(static_cast<int>(cudaDeviceSynchronize()));
  }

  SeamError create_gemm(std::unique_ptr<IGemm>& out) noexcept override {
    if (!initialized_) return SeamError::kNotInitialized;
    out.reset(new (std::nothrow) CudaGemm());
    return out ? SeamError::kOk : SeamError::kOutOfMemory;
  }

 private:
  bool initialized_ = false;
};

#else  // !OKAKI_CUDA_BACKEND_ENABLED
// Fail-closed stub: every operation reports kUnsupported. Without a toolkit
// even a toolkit-shaped binary reports kUnsupported rather than pretending to
// serve device work.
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
  SeamError copy_host_to_device(const void*, std::size_t, IDeviceBuffer&, std::size_t) noexcept override {
    return SeamError::kUnsupported;
  }
  SeamError synchronize() noexcept override { return SeamError::kUnsupported; }
};
#endif  // OKAKI_CUDA_BACKEND_ENABLED
}  // namespace

std::unique_ptr<IBackend> create_cuda_backend() noexcept {
#ifdef OKAKI_CUDA_BACKEND_ENABLED
  return std::make_unique<CudaBackend>();
#else
  return std::make_unique<StubCudaBackend>();
#endif
}

}  // namespace okaki::backend::cuda