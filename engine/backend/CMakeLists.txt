# Backend abstraction seam (design §4.2, ARC-003/004): vendor-neutral
# interfaces + error naming, plus the contract test that every adapter
# honours. Vendor adapters are subdirectories of this folder; the CUDA
# adapter is optional (OKAKI_BACKEND_CUDA) so hosts without a toolkit still
# build the seam and its contract test.
add_library(okaki_backend_seam STATIC src/seam_names.cpp src/gemm_cache.cpp)
target_include_directories(okaki_backend_seam PUBLIC include)
target_compile_features(okaki_backend_seam PUBLIC cxx_std_20)

if(OKAKI_BACKEND_CUDA)
  add_subdirectory(cuda)
endif()

add_executable(seam_contract_test tests/seam_contract_test.cpp)
target_link_libraries(seam_contract_test PRIVATE okaki_backend_seam okaki_test_backends)
add_test(NAME seam_contract_test COMMAND seam_contract_test)

add_executable(gemm_cache_test tests/gemm_cache_test.cpp)
target_link_libraries(gemm_cache_test PRIVATE okaki_backend_seam okaki_test_backends)
add_test(NAME gemm_cache_test COMMAND gemm_cache_test)