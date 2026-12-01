# CUDA backend adapter seam (design §4.2, ARC-003/004). M0 provides only the
# boundary: vendor CUDA types must stay behind this seam, and the real cuBLASLt
# path lands in M5 (PR-034/PR-035). No CUDA toolkit headers are required here
# so the seam configures/builds on any C++20 host.
add_library(okaki_backend_cuda STATIC src/seam.cpp)
target_include_directories(okaki_backend_cuda PUBLIC include)
target_compile_features(okaki_backend_cuda PUBLIC cxx_std_20)
add_executable(seam_test tests/seam_test.cpp)
target_link_libraries(seam_test PRIVATE okaki_backend_cuda)
add_test(NAME seam_test COMMAND seam_test)
