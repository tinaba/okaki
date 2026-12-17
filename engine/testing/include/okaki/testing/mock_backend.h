// In-process mock backend (test double for the seam): exercises the full
// IBackend lifecycle on CPU memory with allocation accounting, so PR-035+
// core logic and the contract test can run on hosts without a GPU. Lives
// behind the seam exactly like a vendor adapter (ARC-003/004).
#pragma once

#include <cstddef>
#include <memory>
#include <string>

#include "okaki/backend/seam.h"

namespace okaki::testing {

// The seam types live in okaki::backend; import them so adapter-shaped test
// doubles read like the interfaces they implement.
using backend::IEvent;
using backend::IBackend;
using backend::IDeviceBuffer;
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
  std::size_t synchronize_calls = 0;
};

class MockBackend final : public IBackend {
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

  SeamError create_stream(std::unique_ptr<IStream>& out) noexcept override;
  SeamError create_event(std::unique_ptr<IEvent>& out) noexcept override;
  SeamError synchronize() noexcept override;

  const MockBackendStats& stats() const noexcept { return stats_; }

 private:
  MockBackendConfig config_;
  MockBackendStats stats_;
  bool initialized_ = false;
};

}  // namespace okaki::testing