#include "okaki/testing/mock_backend.h"

#include <cstdlib>
#include <new>
#include <utility>

namespace okaki::testing {

// Matches the using-declarations in mock_backend.h.
using backend::IEvent;
using backend::IBackend;
using backend::IDeviceBuffer;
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

}  // namespace okaki::testing