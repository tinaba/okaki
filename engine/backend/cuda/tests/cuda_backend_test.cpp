// CUDA adapter stub test: verifies backend identity, the fail-closed stub
// contract (no toolkit => every operation is kUnsupported), and the anchors
// of the numeric cudaError_t -> SeamError translation table.
#include <cstdlib>
#include <string>
#include <utility>

#include "okaki/backend/cuda_backend.h"
#include "okaki/backend/seam.h"

namespace {

void expect_true(bool cond) {
  if (!cond) {
    std::abort();
  }
}

void expect_seam(okaki::backend::SeamError actual, okaki::backend::SeamError expected) {
  if (actual != expected) {
    std::abort();
  }
}

void test_backend_identity() {
  expect_true(okaki::backend::cuda::backend_name() == "cuda");
  // The toolkit-availability flag must agree with the compile mode.
#ifdef OKAKI_CUDA_BACKEND_ENABLED
  expect_true(okaki::backend::cuda::cuda_backend_toolkit_available());
#else
  expect_true(!okaki::backend::cuda::cuda_backend_toolkit_available());
#endif
}

/// Without a toolkit the backend is a fail-closed stub: every operation is
/// kUnsupported regardless of any device that may exist on the host.
void test_stub_fails_closed() {
#ifdef OKAKI_CUDA_BACKEND_ENABLED
  // Toolkit-enabled build: the real backend is exercised by GPU hosts (CI
  // workflow_dispatch); nothing to assert on a toolkit-less runner.
#else
  auto backend = okaki::backend::cuda::create_cuda_backend();
  expect_true(backend != nullptr);
  expect_seam(backend->initialize(), okaki::backend::SeamError::kUnsupported);
  expect_true(backend->device_count() == 0);
  std::string name;
  expect_seam(backend->device_name(0, name), okaki::backend::SeamError::kUnsupported);
  std::unique_ptr<okaki::backend::IDeviceBuffer> device_buffer;
  std::unique_ptr<okaki::backend::IPinnedBuffer> pinned_buffer;
  expect_seam(backend->allocate_device(0, 1024, device_buffer),
              okaki::backend::SeamError::kUnsupported);
  expect_seam(backend->allocate_pinned(1024, pinned_buffer),
              okaki::backend::SeamError::kUnsupported);
  std::unique_ptr<okaki::backend::IStream> stream;
  expect_seam(backend->create_stream(stream), okaki::backend::SeamError::kUnsupported);
  expect_seam(backend->synchronize(), okaki::backend::SeamError::kUnsupported);
#endif
}

void test_status_translation_anchors() {
  using okaki::backend::SeamError;
  using okaki::backend::cuda::translate_cuda_status;
  // Anchors at stable ABI values; the toolkit-enabled build cross-checks the
  // full table against cudaError_t via static_asserts.
  expect_seam(translate_cuda_status(0), SeamError::kOk);
  expect_seam(translate_cuda_status(1), SeamError::kInvalidArgument);     // InvalidValue
  expect_seam(translate_cuda_status(2), SeamError::kOutOfMemory);         // MemoryAllocation
  expect_seam(translate_cuda_status(3), SeamError::kNotInitialized);      // InitializationError
  expect_seam(translate_cuda_status(401), SeamError::kInvalidState);      // IllegalState
  expect_seam(translate_cuda_status(100), SeamError::kUnsupported);       // NoDevice
  expect_seam(translate_cuda_status(101), SeamError::kInvalidArgument);   // InvalidDevice
  expect_seam(translate_cuda_status(999), SeamError::kInternal);          // Unknown
  expect_seam(translate_cuda_status(12345), SeamError::kInternal);        // unmapped -> internal
}

}  // namespace

int main() {
  test_backend_identity();
  test_stub_fails_closed();
  test_status_translation_anchors();
  return 0;
}