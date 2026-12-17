# okaki-engine binary (PR-016): bootstrap + gRPC services. Only configured
# when gRPC service stubs were generated (see engine/proto).
find_package(gRPC CONFIG REQUIRED)
find_package(protobuf CONFIG REQUIRED)

# Service + state layer as a library so tests can exercise it without main.cpp.
add_library(okaki_engine STATIC
  src/engine_state.cpp
  src/engine_server.cpp
  src/generation.cpp)
target_include_directories(okaki_engine PUBLIC include)
target_link_libraries(okaki_engine PUBLIC
  okaki_engine_proto
  okaki_core
  okaki_gpu
  gRPC::grpc++
  protobuf::libprotobuf)

add_executable(okaki-engine src/main.cpp)
target_link_libraries(okaki-engine PRIVATE okaki_engine)

add_executable(engine_state_test tests/engine_state_test.cpp)
target_link_libraries(engine_state_test PRIVATE okaki_engine okaki_test_support)
add_test(NAME engine_state_test COMMAND engine_state_test)

add_executable(generation_test tests/generation_test.cpp)
target_link_libraries(generation_test PRIVATE okaki_engine okaki_test_support)
add_test(NAME generation_test COMMAND generation_test)
