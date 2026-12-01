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

add_subdirectory(proto)

enable_testing()
add_subdirectory(core)

if(OKAKI_BACKEND_CUDA)
  add_subdirectory(backend/cuda)
endif()
