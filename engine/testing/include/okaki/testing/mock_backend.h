// In-process mock backend (test double for the seam): exercises the full
// IBackend lifecycle on CPU memory with allocation accounting, so PR-035+
// core logic and the contract test can run on hosts without a GPU. Lives
// behind the seam exactly like a vendor adapter (ARC-003/004).
#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include "okaki/backend/gemm_cache.h"
#include "okaki/backend/seam.h"

namespace okaki::testing {

// The seam types live in okaki::backend; import them so adapter-shaped test
// doubles read like the interfaces they implement.
using backend::IEvent;
using backend::IBackend;
using backend::IDeviceBuffer;
using backend::IGemm;
using backend::IPinnedBuffer;
using backend::IStream;
using backend::SeamError;

/// Tunable limits for fault-injection tests.
struct MockBackendConfig {
  std::size_t device_count = 1;
  /// Allocation sizes above this many bytes report kOutOfMemory.
  std::size_t max_allocatable_bytes = 64ULL * 1024 * 1024;
};

/// Counts live mock allocations for leak/accounting assertions.
struct MockBackendStats {
  std::size_t live_device_bytes = 0;
  std::size_t live_pinned_bytes = 0;
  std::size_t live_device_buffers = 0;
  std::size_t live_pinned_buffers = 0;
  std::size_t host_to_device_bytes = 0;
  /// Bytes moved through the queued (copy-stream) primitives; kept separate
  /// from `host_to_device_bytes` so tests can prove weights never ride the
  /// activation path (RT-MEM-002).
  std::size_t queued_host_to_device_bytes = 0;
  std::size_t queued_device_to_host_bytes = 0;
  std::size_t queued_copy_ops = 0;
  std::size_t synchronize_calls = 0;
  std::size_t gemm_calls = 0;
  std::size_t gemm_cache_hits = 0;
  std::size_t gemm_cache_misses = 0;
};

// Not final: focused tests may derive narrow doubles (for example a backend
// without queued-copy support) while reusing the mock's resource accounting.
class MockBackend : public IBackend {
 public:
  explicit MockBackend(MockBackendConfig config = {}) noexcept;
  ~MockBackend() override;

  SeamError initialize() noexcept override;
  std::size_t device_count() const noexcept override;
  SeamError device_name(std::size_t index, std::string& name_out) const noexcept override;

  SeamError allocate_device(std::size_t device_index, std::size_t bytes,
                            std::unique_ptr<IDeviceBuffer>& out) noexcept override;
  SeamError free_device(std::unique_ptr<IDeviceBuffer>& buffer) noexcept override;
  SeamError allocate_pinned(std::size_t bytes, std::unique_ptr<IPinnedBuffer>& out) noexcept override;
  SeamError free_pinned(std::unique_ptr<IPinnedBuffer>& buffer) noexcept override;

  SeamError copy_host_to_device(const void* src, std::size_t bytes,
                                IDeviceBuffer& dst, std::size_t dst_offset) noexcept override;

  SeamError enqueue_copy_host_to_device(const void* src, std::size_t bytes, IDeviceBuffer& dst,
                                        std::size_t dst_offset, IStream& copy_stream) noexcept override;
  SeamError enqueue_copy_device_to_host(const IDeviceBuffer& src, std::size_t src_offset, void* dst,
                                        std::size_t bytes, IStream& copy_stream) noexcept override;

  SeamError create_stream(std::unique_ptr<IStream>& out) noexcept override;
  SeamError create_event(std::unique_ptr<IEvent>& out) noexcept override;
  SeamError synchronize() noexcept override;

  /// CPU reference GEMM exercising the RT-BE-009/010 algorithm-cache path
  /// end to end on GPU-less hosts (fp32 column-major, batch 1 only).
  SeamError create_gemm(std::unique_ptr<IGemm>& out) noexcept override;

  const MockBackendStats& stats() const noexcept { return stats_; }

 private:
  MockBackendConfig config_;
  MockBackendStats stats_;
  backend::GemmAlgorithmCache gemm_cache_ = backend::GemmAlgorithmCache(8);
  bool initialized_ = false;
};

}  // namespace okaki::testing