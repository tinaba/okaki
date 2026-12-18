# Okaki runtime core (`okaki-engine`) — C++20, CMake + vcpkg manifest mode.
# Design §14.1 / D1: MSVC /W4 /permissive- is the certified-compiler policy;
# clang-tidy runs over the same translation units (OSS-002 tooling gate).
cmake_minimum_required(VERSION 3.24)
project(okaki_engine VERSION 0.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(OKAKI_PROTO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../proto")

option(OKAKI_BACKEND_CUDA "Build the CUDA backend adapter seam" OFF)
option(OKAKI_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)

# Unity (jumbo) build batches a target's translation units into fewer .cxx
# files: fewer compiler invocations and less duplicated header parsing.
# Default OFF so local builds keep per-file diagnostics; the CI presets
# (engine/CMakePresets.json) turn it ON. Generated protobuf/gRPC sources are
# excluded in engine/proto/CMakeLists.txt, and the clang-tidy preset keeps
# unity OFF so every TU stays in compile_commands.json.
option(OKAKI_UNITY_BUILD "Compile targets in unity (jumbo) batches" OFF)
if(OKAKI_UNITY_BUILD)
  set(CMAKE_UNITY_BUILD ON)
  set(CMAKE_UNITY_BUILD_BATCH_SIZE 8)
endif()

add_compile_options(
  $<$<CXX_COMPILER_ID:MSVC>:/W4>
  $<$<CXX_COMPILER_ID:MSVC>:/permissive->
  $<$<CXX_COMPILER_ID:MSVC>:/utf-8>
  $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall\;-Wextra\;-Wpedantic>
)
if(OKAKI_WARNINGS_AS_ERRORS)
  add_compile_options(
    $<$<CXX_COMPILER_ID:MSVC>:/WX>
    $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Werror>
  )
endif()
if(MSVC)
  # gRPC's umbrella header deprecates experimental::IdentityKeyCertPair; MSVC
  # surfaces C4996 from STL template instantiation in every TU that includes
  # the generated stubs (gcc does not). Third-party deprecation noise: drop it
  # project-wide on MSVC only, keeping /WX meaningful for our own code.
  add_compile_options(/wd4996)
  # windows.h must never install min/max macros: the unity build leaks them
  # into sibling TUs and breaks std::max / numeric_limits<>::max (MSVC C2589).
  add_compile_options(-DNOMINMAX)
endif()

add_subdirectory(proto)

enable_testing()
add_subdirectory(testing)
add_subdirectory(core)
add_subdirectory(kernels)

add_subdirectory(backend)

add_subdirectory(gpu)

# The serving binary needs gRPC service stubs; skip it when gRPC is absent so
# the message-only core build still configures (CI lint job installs gRPC).
find_package(gRPC CONFIG QUIET)
if(gRPC_FOUND)
  add_subdirectory(main)
else()
  message(STATUS "okaki: gRPC not found - okaki-engine binary skipped (install via vcpkg)")
endif()
