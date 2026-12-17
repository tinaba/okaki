// Contract test for the backend abstraction seam (ARC-003/004): exercises the
// vendor-neutral IBackend surface through the mock backend so the same
// contract every adapter must honour is verified on hosts without a GPU.
#include <cstdint>
#include <cstdio>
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

/// Fully stamped cacheable key for the mock GEMM contract tests (RT-BE-009
/// requires GPU identity; op geometry must be non-zero).
okaki::backend::GemmKey make_gemm_key(std::uint32_t m, std::uint32_t n, std::uint32_t k,
                                      std::int64_t lda, std::int64_t ldb, std::int64_t ldd) noexcept {
  okaki::backend::GemmKey key{};
  std::snprintf(key.gpu_arch.data(), key.gpu_arch.size(), "sm_mock");
  std::snprintf(key.driver_version.data(), key.driver_version.size(), "560.00");
  std::snprintf(key.runtime_version.data(), key.runtime_version.size(), "12060");
  std::snprintf(key.library_version.data(), key.library_version.size(), "12060");
  key.op.m = m;
  key.op.n = n;
  key.op.k = k;
  key.layout.leading_dim_a = lda;
  key.layout.leading_dim_b = ldb;
  key.layout.leading_dim_d = ldd;
  key.layout.batch_count = 1;
  return key;
}

void test_gemm_requires_initialization() {
  okaki::testing::MockBackend backend;
  std::unique_ptr<okaki::backend::IGemm> gemm;
  CHECK_TRUE(backend.create_gemm(gemm) == okaki::backend::SeamError::kNotInitialized);
  CHECK_TRUE(gemm == nullptr);
}

void test_gemm_null_pointers_rejected() {
  okaki::testing::MockBackend backend;
  CHECK_OK(backend.initialize());
  std::unique_ptr<okaki::backend::IGemm> gemm;
  CHECK_OK(backend.create_gemm(gemm));
  std::unique_ptr<okaki::backend::IStream> stream;
  CHECK_OK(backend.create_stream(stream));

  float matrix[4] = {1.0f, 2.0f, 3.0f, 4.0f};
  const auto key = make_gemm_key(2, 2, 2, 2, 2, 2);
  CHECK_TRUE(gemm->matmul(key, nullptr, matrix, matrix + 2, *stream) ==
             okaki::backend::SeamError::kInvalidArgument);
  CHECK_TRUE(gemm->matmul(key, matrix, matrix, nullptr, *stream) ==
             okaki::backend::SeamError::kInvalidArgument);
}

void test_gemm_reference_matmul_and_cache_routing() {
  okaki::testing::MockBackend backend;
  CHECK_OK(backend.initialize());
  std::unique_ptr<okaki::backend::IGemm> gemm;
  CHECK_OK(backend.create_gemm(gemm));
  std::unique_ptr<okaki::backend::IStream> stream;
  CHECK_OK(backend.create_stream(stream));

  // D(m=2,n=2) = A(2x3) * B(3x2), column-major.
  //   A = [[1, 3, 5], [2, 4, 6]] (columns (1,2), (3,4), (5,6))
  //   B = [[1, 0], [0, 1], [0, 0]]
  //   D = [[1, 3], [2, 4]]
  const float a[6] = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f};
  const float b[6] = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
  float d[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  const auto key = make_gemm_key(2, 2, 3, 2, 3, 2);

  CHECK_OK(gemm->matmul(key, a, b, d, *stream));
  CHECK_TRUE(d[0] == 1.0f);
  CHECK_TRUE(d[1] == 2.0f);
  CHECK_TRUE(d[2] == 3.0f);
  CHECK_TRUE(d[3] == 4.0f);

  // Identical key routes through the RT-BE-009 cache: miss then hit.
  CHECK_OK(gemm->matmul(key, a, b, d, *stream));
  CHECK_TRUE(backend.stats().gemm_calls == 2);
  CHECK_TRUE(backend.stats().gemm_cache_misses == 1);
  CHECK_TRUE(backend.stats().gemm_cache_hits == 1);
}

void test_gemm_unsupported_shapes_fail_closed() {
  okaki::testing::MockBackend backend;
  CHECK_OK(backend.initialize());
  std::unique_ptr<okaki::backend::IGemm> gemm;
  CHECK_OK(backend.create_gemm(gemm));
  std::unique_ptr<okaki::backend::IStream> stream;
  CHECK_OK(backend.create_stream(stream));

  float matrix[8] = {};
  // Non-fp32 operand type: kUnsupported, never silently reinterpreted.
  auto fp16_key = make_gemm_key(2, 2, 2, 2, 2, 2);
  fp16_key.op.type_a = okaki::backend::GemmDataType::kFp16;
  CHECK_TRUE(gemm->matmul(fp16_key, matrix, matrix, matrix + 4, *stream) ==
             okaki::backend::SeamError::kUnsupported);
  // Batched invocation: beyond this foundation's scope, kUnsupported.
  auto batched_key = make_gemm_key(2, 2, 2, 2, 2, 2);
  batched_key.layout.batch_count = 2;
  CHECK_TRUE(gemm->matmul(batched_key, matrix, matrix, matrix + 4, *stream) ==
             okaki::backend::SeamError::kUnsupported);
  // Zero geometry: invalid argument, not an empty success.
  auto zero_key = make_gemm_key(0, 2, 2, 2, 2, 2);
  CHECK_TRUE(gemm->matmul(zero_key, matrix, matrix, matrix + 4, *stream) ==
             okaki::backend::SeamError::kInvalidArgument);
  // Leading dimension below the stored row count: invalid argument.
  auto bad_ld_key = make_gemm_key(2, 2, 3, 2, 1, 2);
  CHECK_TRUE(gemm->matmul(bad_ld_key, matrix, matrix, matrix + 4, *stream) ==
             okaki::backend::SeamError::kInvalidArgument);
  CHECK_TRUE(backend.stats().gemm_calls == 0);
}

}  // namespace

int main() {
  test_error_names_are_distinct();
  test_lifecycle_and_enumeration();
  test_device_buffer_accounting();
  test_allocation_rejections();
  test_pinned_buffer_roundtrip();
  test_gemm_requires_initialization();
  test_gemm_null_pointers_rejected();
  test_gemm_reference_matmul_and_cache_routing();
  test_gemm_unsupported_shapes_fail_closed();
  return 0;
}