# CUDA backend adapter (design §4.2, ARC-003): the only place vendor CUDA
# types may appear. Builds on any C++20 host: without a CUDA toolkit the
# adapter compiles as a fail-closed stub (every operation reports
# SeamError::kUnsupported). The runtime/cuBLASLt path (PR-035) compiles behind
# OKAKI_CUDA_BACKEND_ENABLED, which this file sets only when the toolkit is
# actually found, so toolkit-less hosts always get the stub.
find_package(CUDAToolkit QUIET COMPONENTS cudart cublasLt)
if(CUDAToolkit_FOUND)
  set(OKAKI_CUDA_BACKEND_ENABLED ON)
else()
  set(OKAKI_CUDA_BACKEND_ENABLED OFF)
  message(STATUS "okaki: CUDA toolkit not found - CUDA backend builds as fail-closed stub")
endif()

add_library(okaki_backend_cuda STATIC src/cuda_backend.cpp)
target_include_directories(okaki_backend_cuda PUBLIC include)
target_compile_features(okaki_backend_cuda PUBLIC cxx_std_20)
target_link_libraries(okaki_backend_cuda PUBLIC okaki_backend_seam)

if(OKAKI_CUDA_BACKEND_ENABLED)
  target_compile_definitions(okaki_backend_cuda PUBLIC OKAKI_CUDA_BACKEND_ENABLED)
  # Vendor libs stay PRIVATE: the seam header never exposes vendor types, so
  # consumers must not need the toolkit on their include path.
  target_link_libraries(okaki_backend_cuda PRIVATE CUDA::cudart CUDA::cublasLt)
endif()

add_executable(cuda_backend_test tests/cuda_backend_test.cpp)
target_link_libraries(cuda_backend_test PRIVATE okaki_backend_cuda)
add_test(NAME cuda_backend_test COMMAND cuda_backend_test)
