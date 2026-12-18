#include "okaki/diag_routes.h"

#include <cassert>
#include <string>
#include <thread>
#include <vector>

#include "okaki/testing/assert_liveness.h"

namespace {

void default_reports_every_class_pending() {
    const okaki::core::RouteReporter reporter;
    const std::vector<std::string> routes = reporter.routes();
    assert(routes.size() == okaki::core::kOperationClasses.size());
    for (std::size_t i = 0; i < routes.size(); ++i) {
        const std::string expected =
            std::string(okaki::core::kOperationClasses[i]) + "=pending";
        assert(routes[i] == expected);
    }
}

void registered_route_replaces_pending_in_matrix_order() {
    okaki::core::RouteReporter reporter;
    assert(reporter.set_route("gemm", "cuda/cublaslt-gemm"));
    assert(reporter.set_route("attention", "cuda/paged-attention"));
    const std::vector<std::string> routes = reporter.routes();
    assert(routes.size() == okaki::core::kOperationClasses.size());
    // Deterministic matrix order regardless of registration order.
    assert(routes[0] == "gemm=cuda/cublaslt-gemm");
    assert(routes[4] == "attention=cuda/paged-attention");
    assert(routes[1] == "dequantization=pending");
    // Last registration wins.
    assert(reporter.set_route("gemm", "cuda/custom-gemm"));
    assert(reporter.routes()[0] == "gemm=cuda/custom-gemm");
}

void unknown_or_empty_inputs_are_rejected_fail_closed() {
    okaki::core::RouteReporter reporter;
    assert(!okaki::core::is_known_operation("gemm "));
    assert(!okaki::core::is_known_operation(""));
    assert(!okaki::core::is_known_operation("layernorm"));  // not in matrix
    assert(!reporter.set_route("layernorm", "cuda/x"));
    assert(!reporter.set_route("gemm", ""));
    // Rejected input never touched state: every class is still pending.
    for (const std::string& route : reporter.routes()) {
        assert(route.find("=pending") != std::string::npos);
    }
    assert(reporter.routes()[0] == "gemm=pending");
}

void concurrent_readers_do_not_tear_snapshots() {
    okaki::core::RouteReporter reporter;
    assert(reporter.set_route("gemm", "cuda/cublaslt-gemm"));
    constexpr int kWriterCount = 4;
    std::vector<std::thread> writers;
    writers.reserve(kWriterCount);  // pre-allocate: no reallocation in the loop
    for (int i = 0; i < kWriterCount; ++i) {
        writers.emplace_back([&reporter, i] {
            for (int step = 0; step < 1000; ++step) {
                assert(reporter.set_route("sampling", "cuda/greedy"));
                assert(reporter.routes().size() ==
                       okaki::core::kOperationClasses.size());
            }
        });
    }
    for (std::thread& writer : writers) {
        writer.join();
    }
}

}  // namespace

int main() {
    const int guard = okaki::testing::guard_assertions_are_live();
    if (guard != 0) {
        return guard;
    }
    default_reports_every_class_pending();
    registered_route_replaces_pending_in_matrix_order();
    unknown_or_empty_inputs_are_rejected_fail_closed();
    concurrent_readers_do_not_tear_snapshots();
    return 0;
}