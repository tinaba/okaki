add_library(okaki_core STATIC
  src/version.cpp
  src/handshake_policy.cpp
  src/diag_routes.cpp
  src/gguf_reader.cpp
  src/gguf_tensor_table.cpp
  src/gguf_metadata.cpp
  src/tokenizer.cpp
  src/bpe_merges.cpp
  src/bpe_encode.cpp
  src/chat_template_parse.cpp
  src/chat_template_render.cpp
  src/mapped_file.cpp
  src/sha256.cpp
  src/model_digest.cpp
  src/kv_block_manager.cpp
  src/scheduler_queue.cpp
  src/batch_loop.cpp
  src/overload.cpp
  src/cancellation.cpp
  src/sampling.cpp
  src/json_constraint.cpp
  src/weight_loader.cpp
  src/hybrid_executor.cpp)
target_compile_definitions(okaki_core PUBLIC OKAKI_ENGINE_VERSION=\"${PROJECT_VERSION}\")
target_include_directories(okaki_core PUBLIC include)
target_compile_features(okaki_core PUBLIC cxx_std_20)
# The weight loader places tensors through the backend seam (PR-039,
# RT-MEM-001); the seam types are part of okaki_core's public surface.
target_link_libraries(okaki_core PUBLIC okaki_backend_seam)
# Hybrid plans (PR-047, RT-MEM-002/006) execute offloaded layers with the
# portable CPU kernels; the dependency stays private (implementation detail).
target_link_libraries(okaki_core PRIVATE okaki_kernels)

add_executable(version_test tests/version_test.cpp)
target_link_libraries(version_test PRIVATE okaki_core okaki_test_support)
add_test(NAME version_test COMMAND version_test)

add_executable(handshake_policy_test tests/handshake_policy_test.cpp)
target_link_libraries(handshake_policy_test PRIVATE okaki_core okaki_test_support)
add_test(NAME handshake_policy_test COMMAND handshake_policy_test)

add_executable(diag_routes_test tests/diag_routes_test.cpp)
target_link_libraries(diag_routes_test PRIVATE okaki_core okaki_test_support)
add_test(NAME diag_routes_test COMMAND diag_routes_test)

add_executable(gguf_reader_test tests/gguf_reader_test.cpp)
target_link_libraries(gguf_reader_test PRIVATE okaki_core okaki_test_support)
add_test(NAME gguf_reader_test COMMAND gguf_reader_test)

add_executable(gguf_tensor_table_test tests/gguf_tensor_table_test.cpp)
target_link_libraries(gguf_tensor_table_test PRIVATE okaki_core okaki_test_support)
add_test(NAME gguf_tensor_table_test COMMAND gguf_tensor_table_test)

# The corpus generator is test-only: it exists to feed the driver, so it is
# compiled into that executable rather than into okaki_core.
add_executable(gguf_fuzz_lite_test tests/gguf_fuzz_lite_test.cpp tests/gguf_fuzz_corpus.cpp)
target_link_libraries(gguf_fuzz_lite_test PRIVATE okaki_core okaki_test_support)
add_test(NAME gguf_fuzz_lite_test COMMAND gguf_fuzz_lite_test)

add_executable(gguf_metadata_test tests/gguf_metadata_test.cpp)
target_link_libraries(gguf_metadata_test PRIVATE okaki_core okaki_test_support)
add_test(NAME gguf_metadata_test COMMAND gguf_metadata_test)

add_executable(tokenizer_test tests/tokenizer_test.cpp)
target_link_libraries(tokenizer_test PRIVATE okaki_core okaki_test_support)
add_test(NAME tokenizer_test COMMAND tokenizer_test)

add_executable(bpe_merges_test tests/bpe_merges_test.cpp)
target_link_libraries(bpe_merges_test PRIVATE okaki_core okaki_test_support)
add_test(NAME bpe_merges_test COMMAND bpe_merges_test)

add_executable(bpe_encode_test tests/bpe_encode_test.cpp)
target_link_libraries(bpe_encode_test PRIVATE okaki_core okaki_test_support)
add_test(NAME bpe_encode_test COMMAND bpe_encode_test)

add_executable(chat_template_parse_test tests/chat_template_parse_test.cpp)
target_link_libraries(chat_template_parse_test PRIVATE okaki_core okaki_test_support)
add_test(NAME chat_template_parse_test COMMAND chat_template_parse_test)

add_executable(chat_template_render_test tests/chat_template_render_test.cpp)
target_link_libraries(chat_template_render_test PRIVATE okaki_core okaki_test_support)
add_test(NAME chat_template_render_test COMMAND chat_template_render_test)

# The conformance vector runner (tests/conformance, REF-008): a test-only
# executable the Python conformance harness drives with one corpus input at a
# time (see tests/conformance_runner.cpp for the protocol). Not a ctest case:
# the harness owns pass/fail reporting for the corpus it runs.
add_executable(okaki_conformance_runner tests/conformance_runner.cpp)
target_link_libraries(okaki_conformance_runner PRIVATE okaki_core)

add_executable(sha256_test tests/sha256_test.cpp)
target_link_libraries(sha256_test PRIVATE okaki_core okaki_test_support)
add_test(NAME sha256_test COMMAND sha256_test)

# OD-12 locator verification (issue #190): the pre-mapping file digest check.
add_executable(model_digest_test tests/model_digest_test.cpp)
target_link_libraries(model_digest_test PRIVATE okaki_core okaki_test_support)
add_test(NAME model_digest_test COMMAND model_digest_test)

# Weight placement runs against the mock backend seam (PR-039), so the test
# double is a link dependency here rather than in the backend directory.
add_executable(weight_loader_test tests/weight_loader_test.cpp)
target_link_libraries(weight_loader_test PRIVATE okaki_core okaki_test_backends okaki_test_support)
add_test(NAME weight_loader_test COMMAND weight_loader_test)

# Hybrid plan execution runs against the mock backend seam (PR-047), same
# shape as the weight-loader test above.
add_executable(hybrid_executor_test tests/hybrid_executor_test.cpp)
target_link_libraries(hybrid_executor_test PRIVATE okaki_core okaki_test_backends okaki_test_support)
add_test(NAME hybrid_executor_test COMMAND hybrid_executor_test)

# Sampling and constrained decoding (PR-048, RT-API-008): temperature/top-k/
# top-p over a logits row and the JSON-Schema acceptance machine.
add_executable(sampling_test tests/sampling_test.cpp)
target_link_libraries(sampling_test PRIVATE okaki_core okaki_test_support)
add_test(NAME sampling_test COMMAND sampling_test)

add_executable(json_constraint_test tests/json_constraint_test.cpp)
target_link_libraries(json_constraint_test PRIVATE okaki_core okaki_test_support)
add_test(NAME json_constraint_test COMMAND json_constraint_test)

add_executable(kv_block_manager_test tests/kv_block_manager_test.cpp)
target_link_libraries(kv_block_manager_test PRIVATE okaki_core okaki_test_support)
add_test(NAME kv_block_manager_test COMMAND kv_block_manager_test)

add_executable(scheduler_queue_test tests/scheduler_queue_test.cpp)
target_link_libraries(scheduler_queue_test PRIVATE okaki_core okaki_test_support)
add_test(NAME scheduler_queue_test COMMAND scheduler_queue_test)

# Cancellation (PR-049, RT-SRV-009/RT-API-007): stream-close removal and
# bounded KV reclaim.
add_executable(cancellation_test tests/cancellation_test.cpp)
target_link_libraries(cancellation_test PRIVATE okaki_core okaki_test_support)
add_test(NAME cancellation_test COMMAND cancellation_test)

# Overload estimation and 429/Retry-After mapping (PR-050, RT-SRV-008/012).
add_executable(overload_test tests/overload_test.cpp)
target_link_libraries(overload_test PRIVATE okaki_core okaki_test_support)
add_test(NAME overload_test COMMAND overload_test)

add_executable(batch_loop_test tests/batch_loop_test.cpp)
target_link_libraries(batch_loop_test PRIVATE okaki_core okaki_test_support)
add_test(NAME batch_loop_test COMMAND batch_loop_test)

# The compatibility evaluator parses the same machine-readable matrix the Rust
# side validates; skip it where yaml-cpp is absent so the message-only build
# still configures.
find_package(yaml-cpp CONFIG QUIET)
if(NOT yaml-cpp_FOUND)
  # Older yaml-cpp releases expose only the capitalised package config.
  find_package(Yaml-cpp CONFIG QUIET)
endif()
if(yaml-cpp_FOUND OR Yaml-cpp_FOUND)
  target_sources(okaki_core PRIVATE src/compat_eval.cpp src/template_gate.cpp)
  if(TARGET yaml-cpp::yaml-cpp)
    target_link_libraries(okaki_core PUBLIC yaml-cpp::yaml-cpp)
  else()
    target_link_libraries(okaki_core PUBLIC yaml-cpp)
  endif()
  add_executable(compat_eval_test tests/compat_eval_test.cpp)
  target_link_libraries(compat_eval_test PRIVATE okaki_core okaki_test_support)
  add_test(NAME compat_eval_test COMMAND compat_eval_test)
  add_executable(template_gate_test tests/template_gate_test.cpp)
  target_link_libraries(template_gate_test PRIVATE okaki_core okaki_test_support)
  add_test(NAME template_gate_test COMMAND template_gate_test)
else()
  message(STATUS "okaki: yaml-cpp not found - compat evaluator skipped (install via vcpkg)")
endif()
