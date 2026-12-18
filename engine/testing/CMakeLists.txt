# Test-only support for the engine's C++ test targets. No product target links
# this library, so nothing here ships in `okaki-engine`.
add_library(okaki_test_support INTERFACE)
target_include_directories(okaki_test_support INTERFACE "${CMAKE_CURRENT_LIST_DIR}/include")
target_compile_features(okaki_test_support INTERFACE cxx_std_20)

# Mock backend: in-process test double for the vendor-neutral backend seam
# (engine/backend/include/okaki/backend/seam.h). Implements the seam on CPU
# memory with allocation accounting so adapter contracts and core logic run
# on hosts without a GPU.
add_library(okaki_test_backends STATIC src/mock_backend.cpp)
target_include_directories(okaki_test_backends PUBLIC include)
target_link_libraries(okaki_test_backends PUBLIC okaki_backend_seam)
target_compile_features(okaki_test_backends PUBLIC cxx_std_20)
