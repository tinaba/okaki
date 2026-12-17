# CUDA backend adapter (design §4.2, ARC-003): the only place vendor CUDA
# types may appear. Builds on any C++20 host: without a CUDA toolkit the
# adapter compiles as a fail-closed stub (every operation reports
# SeamError::kUnsupported). The real runtime/cuBLASLt path lands in PR-035
# behind OKAKI_CUDA_BACKEND_ENABLED, which CMake sets only when the toolkit
# is found.
add_library(okaki_backend_cuda STATIC src/cuda_backend.cpp)
target_include_directories(okaki_backend_cuda PUBLIC include)
target_compile_features(okaki_backend_cuda PUBLIC cxx_std_20)
target_link_libraries(okaki_backend_cuda PUBLIC okaki_backend_seam)

if(OKAKI_CUDA_BACKEND_ENABLED)
  target_compile_definitions(okaki_backend_cuda PUBLIC OKAKI_CUDA_BACKEND_ENABLED)
  target_link_libraries(okaki_backend_cuda PRIVATE CUDA::cudart)
endif()

add_executable(cuda_backend_test tests/cuda_backend_test.cpp)
target_link_libraries(cuda_backend_test PRIVATE okaki_backend_cuda)
add_test(NAME cuda_backend_test COMMAND cuda_backend_test)
