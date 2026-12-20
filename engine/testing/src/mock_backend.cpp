#include "okaki/testing/mock_backend.h"

#include <cstdlib>
#include <cstring>
#include <new>
#include <utility>

namespace okaki::testing {

// Matches the using-declarations in mock_backend.h.
using backend::IEvent;
using backend::IBackend;
using backend::IDeviceBuffer;
using backend::IGemm;
using backend::IPinnedBuffer;
using backend::IStream;
using backend::SeamError;

namespace {

class MockDeviceBuffer final : public IDeviceBuffer {
 public:
  MockDeviceBuffer(void* ptr, std::size_t size, std::size_t device_index) noexcept
      : ptr_(ptr), size_(size), device_index_(device_index) {}
  ~MockDeviceBuffer() override { std::free(ptr_); }

  void* data() const noexcept override { return ptr_; }
  std::size_t size_bytes() const noexcept override { return size_; }
  std::size_t device_index() const noexcept override { return device_index_; }

 private:
  void* ptr_;
  std::size_t size_;
  std::size_t device_index_;
};

class MockPinnedBuffer final : public IPinnedBuffer {
 public:
  explicit MockPinnedBuffer(std::size_t size) noexcept : ptr_(std::malloc(size)), size_(size) {}
  ~MockPinnedBuffer() override { std::free(ptr_); }

  void* data() const noexcept override { return ptr_; }
  std::size_t size_bytes() const noexcept override { return size_; }

 private:
  void* ptr_;
  std::size_t size_;
};

class MockStream final : public IStream {
 public:
  SeamError synchronize() noexcept override { return SeamError::kOk; }
};

class MockEvent final : public IEvent {
 public:
  SeamError record(IStream&) noexcept override { return SeamError::kOk; }
  SeamError synchronize() noexcept override { return SeamError::kOk; }
};

/// CPU reference GEMM: fp32, column-major, batch 1, D = op(A) * op(B) with
/// alpha = 1, beta = 0. Routes algorithm selection through the shared
/// RT-BE-009 cache exactly like a vendor adapter would, so tests exercise
/// cache hit/miss behavior on GPU-less hosts.
class MockGemm final : public IGemm {
 public:
  MockGemm(MockBackendStats& stats, backend::GemmAlgorithmCache& cache) noexcept
      : stats_(stats), cache_(cache) {}

  SeamError matmul(const backend::GemmKey& key, const void* a, const void* b, void* d,
                   IStream&) noexcept override {
    if (a == nullptr || b == nullptr || d == nullptr) return SeamError::kInvalidArgument;

    const auto& op = key.op;
    // Fail closed on anything the mock reference does not model.
    if (op.type_a != backend::GemmDataType::kFp32 || op.type_b != backend::GemmDataType::kFp32 ||
        op.type_d != backend::GemmDataType::kFp32) {
      return SeamError::kUnsupported;
    }
    if (key.layout.layout != 0 || key.layout.batch_count != 1) return SeamError::kUnsupported;
    if (op.m == 0 || op.n == 0 || op.k == 0) return SeamError::kInvalidArgument;

    // Algorithm selection through the cache (RT-BE-009/010): hit reuses the
    // plan, miss "selects" a new one and inserts it. The mock plan is a
    // zero-filled payload; the reference computation below ignores it.
    auto plan = cache_.find(key);
    if (plan) {
      stats_.gemm_cache_hits += 1;
    } else {
      backend::GemmPlan fresh{};
      stats_.gemm_cache_misses += 1;
      const SeamError inserted = cache_.insert(key, fresh);
      if (inserted != SeamError::kOk) return inserted;
    }

    const float* fa = static_cast<const float*>(a);
    const float* fb = static_cast<const float*>(b);
    float* fd = static_cast<float*>(d);

    const std::int64_t lda = key.layout.leading_dim_a;
    const std::int64_t ldb = key.layout.leading_dim_b;
    const std::int64_t ldd = key.layout.leading_dim_d;
    // op(A) is m x k, op(B) is k x n; stored shapes account for transposes.
    const std::int64_t rows_a = op.transpose_a ? op.k : op.m;
    const std::int64_t cols_b = op.transpose_b ? op.k : op.n;
    if (lda < rows_a || ldb < cols_b || ldd < op.m) return SeamError::kInvalidArgument;

    for (std::uint32_t j = 0; j < op.n; ++j) {
      for (std::uint32_t i = 0; i < op.m; ++i) {
        float sum = 0.0f;
        for (std::uint32_t p = 0; p < op.k; ++p) {
          const float av = op.transpose_a ? fa[static_cast<std::int64_t>(i) * lda + p]
                                          : fa[static_cast<std::int64_t>(p) * lda + i];
          const float bv = op.transpose_b ? fb[static_cast<std::int64_t>(p) * ldb + j]
                                          : fb[static_cast<std::int64_t>(j) * ldb + p];
          sum += av * bv;
        }
        fd[static_cast<std::int64_t>(j) * ldd + i] = sum;
      }
    }

    stats_.gemm_calls += 1;
    return SeamError::kOk;
  }

 private:
  MockBackendStats& stats_;
  backend::GemmAlgorithmCache& cache_;
};

}  // namespace

MockBackend::MockBackend(MockBackendConfig config) noexcept : config_(config) {}

MockBackend::~MockBackend() {
  // Fail loudly in tests: a mock still owning live allocations at teardown is
  // a caller accounting bug. std::abort makes the failure visible in ctest.
  if (stats_.live_device_buffers != 0 || stats_.live_pinned_buffers != 0) {
    std::abort();
  }
}

SeamError MockBackend::initialize() noexcept {
  // Idempotent by contract.
  initialized_ = true;
  return SeamError::kOk;
}

std::size_t MockBackend::device_count() const noexcept { return config_.device_count; }

SeamError MockBackend::device_name(std::size_t index, std::string& name_out) const noexcept {
  if (!initialized_) return SeamError::kNotInitialized;
  if (index >= config_.device_count) return SeamError::kInvalidArgument;
  name_out = "mock-device-" + std::to_string(index);
  return SeamError::kOk;
}

SeamError MockBackend::allocate_device(std::size_t device_index, std::size_t bytes,
                                       std::unique_ptr<IDeviceBuffer>& out) noexcept {
  if (!initialized_) return SeamError::kNotInitialized;
  if (device_index >= config_.device_count || bytes == 0) return SeamError::kInvalidArgument;
  if (bytes > config_.max_allocatable_bytes) return SeamError::kOutOfMemory;
  void* ptr = std::malloc(bytes);
  if (ptr == nullptr) return SeamError::kOutOfMemory;
  out.reset(new (std::nothrow) MockDeviceBuffer(ptr, bytes, device_index));
  if (!out) {
    std::free(ptr);
    return SeamError::kOutOfMemory;
  }
  stats_.live_device_bytes += bytes;
  stats_.live_device_buffers += 1;
  return SeamError::kOk;
}

SeamError MockBackend::free_device(std::unique_ptr<IDeviceBuffer>& buffer) noexcept {
  if (!buffer) return SeamError::kInvalidArgument;
  stats_.live_device_bytes -= buffer->size_bytes();
  stats_.live_device_buffers -= 1;
  buffer.reset();
  return SeamError::kOk;
}

SeamError MockBackend::allocate_pinned(std::size_t bytes, std::unique_ptr<IPinnedBuffer>& out) noexcept {
  if (!initialized_) return SeamError::kNotInitialized;
  if (bytes == 0) return SeamError::kInvalidArgument;
  if (bytes > config_.max_allocatable_bytes) return SeamError::kOutOfMemory;
  out.reset(new (std::nothrow) MockPinnedBuffer(bytes));
  if (!out || !out->data()) return SeamError::kOutOfMemory;
  stats_.live_pinned_bytes += bytes;
  stats_.live_pinned_buffers += 1;
  return SeamError::kOk;
}

SeamError MockBackend::free_pinned(std::unique_ptr<IPinnedBuffer>& buffer) noexcept {
  if (!buffer) return SeamError::kInvalidArgument;
  stats_.live_pinned_bytes -= buffer->size_bytes();
  stats_.live_pinned_buffers -= 1;
  buffer.reset();
  return SeamError::kOk;
}

SeamError MockBackend::copy_host_to_device(const void* src, std::size_t bytes,
                                           IDeviceBuffer& dst, std::size_t dst_offset) noexcept {
  if (!initialized_) return SeamError::kNotInitialized;
  if (src == nullptr || bytes == 0 || dst_offset > dst.size_bytes() ||
      bytes > dst.size_bytes() - dst_offset) {
    return SeamError::kInvalidArgument;
  }
  std::memcpy(static_cast<std::uint8_t*>(dst.data()) + dst_offset, src, bytes);
  stats_.host_to_device_bytes += bytes;
  return SeamError::kOk;
}

SeamError MockBackend::enqueue_copy_host_to_device(const void* src, std::size_t bytes,
                                                   IDeviceBuffer& dst, std::size_t dst_offset,
                                                   IStream& copy_stream) noexcept {
  if (!initialized_) return SeamError::kNotInitialized;
  if (src == nullptr || bytes == 0 || dst_offset > dst.size_bytes() ||
      bytes > dst.size_bytes() - dst_offset) {
    return SeamError::kInvalidArgument;
  }
  // The mock executes the copy immediately; the stream and event ordering is
  // what tests observe (real overlap is a vendor-runtime property).
  std::memcpy(static_cast<std::uint8_t*>(dst.data()) + dst_offset, src, bytes);
  copy_stream.synchronize();
  stats_.queued_host_to_device_bytes += bytes;
  stats_.queued_copy_ops += 1;
  return SeamError::kOk;
}

SeamError MockBackend::enqueue_copy_device_to_host(const IDeviceBuffer& src, std::size_t src_offset,
                                                   void* dst, std::size_t bytes,
                                                   IStream& copy_stream) noexcept {
  if (!initialized_) return SeamError::kNotInitialized;
  if (dst == nullptr || bytes == 0 || src_offset > src.size_bytes() ||
      bytes > src.size_bytes() - src_offset) {
    return SeamError::kInvalidArgument;
  }
  std::memcpy(dst, static_cast<const std::uint8_t*>(src.data()) + src_offset, bytes);
  copy_stream.synchronize();
  stats_.queued_device_to_host_bytes += bytes;
  stats_.queued_copy_ops += 1;
  return SeamError::kOk;
}

SeamError MockBackend::create_stream(std::unique_ptr<IStream>& out) noexcept {
  if (!initialized_) return SeamError::kNotInitialized;
  out.reset(new (std::nothrow) MockStream());
  return out ? SeamError::kOk : SeamError::kOutOfMemory;
}

SeamError MockBackend::create_event(std::unique_ptr<IEvent>& out) noexcept {
  if (!initialized_) return SeamError::kNotInitialized;
  out.reset(new (std::nothrow) MockEvent());
  return out ? SeamError::kOk : SeamError::kOutOfMemory;
}

SeamError MockBackend::synchronize() noexcept {
  stats_.synchronize_calls += 1;
  return SeamError::kOk;
}

SeamError MockBackend::create_gemm(std::unique_ptr<IGemm>& out) noexcept {
  if (!initialized_) return SeamError::kNotInitialized;
  out.reset(new (std::nothrow) MockGemm(stats_, gemm_cache_));
  return out ? SeamError::kOk : SeamError::kOutOfMemory;
}

}  // namespace okaki::testing