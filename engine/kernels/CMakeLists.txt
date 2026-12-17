# PR-036 "Kernels I" + PR-037 "Kernels II" + PR-038 "Kernels III": portable
# scalar reference kernels (Q4_K dequantization, elementwise ops, logits
# processing, normalization, RoPE, softmax, activations, attention, KV-cache
# read/write). Vendor-neutral by construction - no
# CUDA or other vendor types cross this boundary (ARC-003/004); CUDA kernel
# bodies live behind the backend adapter and are validated against these
# reference implementations (design §4.1, RT-OP-007).
add_library(okaki_kernels STATIC
  src/activation.cpp
  src/attention.cpp
  src/dequant.cpp
  src/elementwise.cpp
  src/kv_cache.cpp
  src/logits.cpp
  src/norm.cpp
  src/rope.cpp
  src/softmax.cpp)
target_include_directories(okaki_kernels PUBLIC include)
target_compile_features(okaki_kernels PUBLIC cxx_std_20)

add_executable(kernels_test tests/kernels_test.cpp)
target_link_libraries(kernels_test PRIVATE okaki_kernels okaki_test_support)
add_test(NAME kernels_test COMMAND kernels_test)

add_executable(kernels2_test tests/kernels2_test.cpp)
target_link_libraries(kernels2_test PRIVATE okaki_kernels okaki_test_support)
add_test(NAME kernels2_test COMMAND kernels2_test)

add_executable(kernels3_test tests/kernels3_test.cpp)
target_link_libraries(kernels3_test PRIVATE okaki_kernels okaki_test_support)
add_test(NAME kernels3_test COMMAND kernels3_test)