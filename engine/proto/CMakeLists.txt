# C++ codegen from the shared schema (design §14.1: single source of truth,
# TF-01 companion). Message classes landed in M0; gRPC service stubs are
# generated here since the M2 bootstrap (PR-016) declared the grpc vcpkg
# dependency.
#
# Requires protobuf (vcpkg on the certified windows runner, system on dev
# hosts). If protobuf is unavailable the target is skipped with a status
# message; CI always installs it, so a missing package fails the CI build.
find_package(protobuf CONFIG QUIET)
if(NOT protobuf_FOUND)
  message(STATUS "okaki: protobuf not found - okaki_engine_proto skipped (install via vcpkg)")
  return()
endif()

set(OKAKI_PROTO_FILES
  ${OKAKI_PROTO_ROOT}/okaki/engine/v1/lifecycle.proto
  ${OKAKI_PROTO_ROOT}/okaki/engine/v1/admission.proto
  ${OKAKI_PROTO_ROOT}/okaki/engine/v1/inference.proto
  ${OKAKI_PROTO_ROOT}/okaki/engine/v1/diagnostics.proto
)

add_library(okaki_engine_proto STATIC)
target_include_directories(okaki_engine_proto PUBLIC ${CMAKE_CURRENT_BINARY_DIR})
target_compile_features(okaki_engine_proto PUBLIC cxx_std_20)
target_link_libraries(okaki_engine_proto PUBLIC protobuf::libprotobuf)
# Generated code is machine output: silence third-party-style warnings.
target_compile_options(okaki_engine_proto PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/wd4100 /wd4244>
                                                   $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-w>)
# Unity batching saves nothing on machine-generated code and merging separate
# .pb.cc/.grpc.pb.cc into one TU risks internal-symbol collisions; keep this
# target out of unity batches when OKAKI_UNITY_BUILD is ON globally.
set_target_properties(okaki_engine_proto PROPERTIES UNITY_BUILD OFF)
protobuf_generate(TARGET okaki_engine_proto LANGUAGE CPP
  PROTOS ${OKAKI_PROTO_FILES}
  IMPORT_DIRS ${OKAKI_PROTO_ROOT}
  GENERATE_EXTENSIONS .pb.h .pb.cc
  OUT_VAR OKAKI_PROTO_GEN_HDRS)

# gRPC service stubs (PR-016). Optional so the message-only targets still
# configure on hosts without gRPC; the okaki-engine binary requires it.
find_package(gRPC CONFIG QUIET)
if(gRPC_FOUND)
  protobuf_generate(TARGET okaki_engine_proto LANGUAGE grpc
    PROTOS ${OKAKI_PROTO_FILES}
    IMPORT_DIRS ${OKAKI_PROTO_ROOT}
    GENERATE_EXTENSIONS .grpc.pb.h .grpc.pb.cc
    PLUGIN "protoc-gen-grpc=$<TARGET_FILE:gRPC::grpc_cpp_plugin>")
  target_link_libraries(okaki_engine_proto PUBLIC gRPC::grpc++)
else()
  message(STATUS "okaki: gRPC not found - service stubs skipped (okaki-engine binary disabled)")
endif()
