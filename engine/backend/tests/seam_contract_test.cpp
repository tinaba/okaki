// Contract test for the backend abstraction seam (ARC-003/004): exercises the
// vendor-neutral IBackend surface through the mock backend so the same
// contract every adapter must honour is verified on hosts without a GPU.
#include <cstdlib>
#include <iterator>
#include <memory>
#include <string>
#include <utility>

#include "okaki/backend/seam.h"
#include "okaki/testing/mock_backend.h"

namespace {

int g_failures = 0;

#define CHECK_OK(expr)                                                  \
  do {                                                                  \
    auto okaki_seam_error = (expr);                                     \
    if (okaki_seam_error != okaki::backend::SeamError::kOk) {          \
      std::abort();                                                     \
    }                                                                   \
  } while (false)

#define CHECK_TRUE(cond)                        \
  do {                                          \
    if (!(cond)) {                              \
      std::abort();                             \
    }                                           \
  } while (false)

void test_error_names_are_distinct() {
  using okaki::backend::SeamError;
  const SeamError all[] = {
      SeamError::kOk,          SeamError::kInvalidArgument,
      SeamError::kNotInitialized, SeamError::kInvalidState,
      SeamError::kOutOfMemory, SeamError::kUnsupported,
      SeamError::kInternal,
  };
  for (std::size_t i = 0; i < std::size(all); ++i) {
    CHECK_TRUE(okaki::backend::seam_error_name(all[i]) != nullptr);
    CHECK_TRUE(okaki::backend::seam_error_message(all[i]) != nullptr);
    for (std::size_t j = i + 1; j < std::size(all); ++j) {
      CHECK_TRUE(std::string(okaki::backend::seam_error_name(all[i])) !=
                 okaki::backend::seam_error_name(all[j]));
    }
  }
}

void test_lifecycle_and_enumeration() {
  okaki::testing::MockBackendConfig config;
  config.device_count = 2;
  okaki::testing::MockBackend backend(config);

  // Not initialized: device queries must fail closed, not silently.
  std::string name;
  CHECK_TRUE(backend.device_name(0, name) == okaki::backend::SeamError::kNotInitialized);
  std::unique_ptr<okaki::backend::IStream> stream;
  CHECK_TRUE(backend.create_stream(stream) == okaki::backend::SeamError::kNotInitialized);

  CHECK_OK(backend.initialize());
  CHECK_OK(backend.initialize());  // idempotent
  CHECK_TRUE(backend.device_count() == 2);
  CHECK_OK(backend.device_name(1, name));
  CHECK_TRUE(name == "mock-device-1");
  CHECK_TRUE(backend.device_name(2, name) == okaki::backend::SeamError::kInvalidArgument);

  CHECK_OK(backend.create_stream(stream));
  CHECK_TRUE(stream != nullptr);
  CHECK_OK(stream->synchronize());
  std::unique_ptr<okaki::backend::IEvent> event;
  CHECK_OK(backend.create_event(event));
  CHECK_OK(event->record(*stream));
  CHECK_OK(event->synchronize());
  CHECK_OK(backend.synchronize());
  CHECK_TRUE(backend.stats().synchronize_calls == 1);
}

void test_device_buffer_accounting() {
  okaki::testing::MockBackend backend;
  CHECK_OK(backend.initialize());

  std::unique_ptr<okaki::backend::IDeviceBuffer> buffer;
  CHECK_OK(backend.allocate_device(0, 1024, buffer));
  CHECK_TRUE(buffer != nullptr);
  CHECK_TRUE(buffer->data() != nullptr);
  CHECK_TRUE(buffer->size_bytes() == 1024);
  CHECK_TRUE(buffer->device_index() == 0);
  CHECK_TRUE(backend.stats().live_device_bytes == 1024);
  CHECK_TRUE(backend.stats().live_device_buffers == 1);

  // Double free is a detectable invalid argument, not undefined behavior.
  CHECK_OK(backend.free_device(buffer));
  CHECK_TRUE(buffer == nullptr);
  CHECK_TRUE(backend.free_device(buffer) == okaki::backend::SeamError::kInvalidArgument);
  CHECK_TRUE(backend.stats().live_device_bytes == 0);
  CHECK_TRUE(backend.stats().live_device_buffers == 0);
}

void test_allocation_rejections() {
  okaki::testing::MockBackendConfig config;
  config.max_allocatable_bytes = 4096;
  okaki::testing::MockBackend backend(config);
  CHECK_OK(backend.initialize());

  std::unique_ptr<okaki::backend::IDeviceBuffer> device_buffer;
  std::unique_ptr<okaki::backend::IPinnedBuffer> pinned_buffer;
  // Zero size is rejected so failures never alias success sentinels.
  CHECK_TRUE(backend.allocate_device(0, 0, device_buffer) == okaki::backend::SeamError::kInvalidArgument);
  CHECK_TRUE(backend.allocate_pinned(0, pinned_buffer) == okaki::backend::SeamError::kInvalidArgument);
  // Out-of-range device index.
  CHECK_TRUE(backend.allocate_device(1, 16, device_buffer) == okaki::backend::SeamError::kInvalidArgument);
  // Oversize allocation reports OOM (fault injection).
  CHECK_TRUE(backend.allocate_device(0, 8192, device_buffer) == okaki::backend::SeamError::kOutOfMemory);
  CHECK_TRUE(backend.allocate_pinned(8192, pinned_buffer) == okaki::backend::SeamError::kOutOfMemory);
  CHECK_TRUE(backend.stats().live_device_bytes == 0);
  CHECK_TRUE(backend.stats().live_pinned_bytes == 0);
}

void test_pinned_buffer_roundtrip() {
  okaki::testing::MockBackend backend;
  CHECK_OK(backend.initialize());

  std::unique_ptr<okaki::backend::IPinnedBuffer> buffer;
  CHECK_OK(backend.allocate_pinned(256, buffer));
  CHECK_TRUE(buffer->data() != nullptr);
  CHECK_TRUE(buffer->size_bytes() == 256);
  CHECK_TRUE(backend.stats().live_pinned_buffers == 1);
  CHECK_OK(backend.free_pinned(buffer));
  CHECK_TRUE(buffer == nullptr);
  CHECK_TRUE(backend.stats().live_pinned_buffers == 0);
}

}  // namespace

int main() {
  test_error_names_are_distinct();
  test_lifecycle_and_enumeration();
  test_device_buffer_accounting();
  test_allocation_rejections();
  test_pinned_buffer_roundtrip();
  return 0;
}