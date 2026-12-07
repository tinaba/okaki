# Test-only support for the engine's C++ test targets. No product target links
# this library, so nothing here ships in `okaki-engine`.
add_library(okaki_test_support INTERFACE)
target_include_directories(okaki_test_support INTERFACE "${CMAKE_CURRENT_LIST_DIR}/include")
target_compile_features(okaki_test_support INTERFACE cxx_std_20)
