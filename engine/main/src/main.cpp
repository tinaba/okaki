// okaki-engine entry point (PR-016/PR-019): supervises the stdin/stdout
// bootstrap contract with the control plane, runs the compatibility
// evaluation, serves gRPC on loopback, and shuts down gracefully on EOF or
// an explicit SHUTDOWN line.
//
// Bootstrap contract (documented in engine/README.md):
//   * The supervisor writes `TOKEN=<hex>` and `MATRIX_PATH=<abs path>` lines
//     to stdin. The engine blocks until both arrive (or stdin hits EOF).
//   * The engine binds gRPC to 127.0.0.1:0 and prints `OKAKI_BOUND_PORT=<n>`
//     to stdout (flushed) once listening.
//   * Every RPC requires the `x-okaki-instance-token` metadata header to
//     equal the stdin token (SEC-005 surface; gRPC channel is loopback-only).
//   * The supervisor keeps stdin open; EOF or a `SHUTDOWN` line stops the
//     server, and the process exits 0.
//   * Missing token/matrix (EOF first) exits 2 so the supervisor reports
//     OKK-ENG-START-FAILED rather than waiting on a port that never appears.
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

#include <grpcpp/grpcpp.h>

#include "okaki/compat_eval.h"
#include "okaki/engine_server.h"
#include "okaki/engine_state.h"
#include "okaki/gpu/nvml_probe.h"
#include "okaki/version.h"

namespace core = okaki::core;
namespace gpu = okaki::gpu;
using okaki::engine::DiagnosticsServiceImpl;
using okaki::engine::EngineRuntimeState;
using okaki::engine::GenerationSlot;
using okaki::engine::InferenceServiceImpl;
using okaki::engine::LifecycleServiceImpl;

namespace {

// Shared stdin bootstrap state: parsed by the reader thread, consumed by
// main; also carries shutdown requests that may race with server build.
struct StdinBootstrap {
    std::mutex mutex;
    std::condition_variable cv;
    std::string token;
    std::string matrix_path;
    bool done = false;  // EOF reached
    bool shutdown_requested = false;
    grpc::Server* server = nullptr;  // Set after build; guarded by mutex.
};

void stdin_reader(StdinBootstrap* bootstrap) {
    std::string line;
    while (std::getline(std::cin, line)) {
        // Trim trailing \r for CRLF-supervising callers.
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        std::lock_guard<std::mutex> lock(bootstrap->mutex);
        if (line.rfind("TOKEN=", 0) == 0) {
            bootstrap->token = line.substr(6);
        } else if (line.rfind("MATRIX_PATH=", 0) == 0) {
            bootstrap->matrix_path = line.substr(12);
        } else if (line == "SHUTDOWN") {
            bootstrap->shutdown_requested = true;
            if (bootstrap->server != nullptr) {
                bootstrap->server->Shutdown();
            }
        }
        // Unknown lines are ignored: the contract is forward-compatible.
        bootstrap->cv.notify_all();
    }
    std::lock_guard<std::mutex> lock(bootstrap->mutex);
    bootstrap->done = true;
    bootstrap->shutdown_requested = true;
    if (bootstrap->server != nullptr) {
        bootstrap->server->Shutdown();
    }
    bootstrap->cv.notify_all();
}

std::string operating_system_id() {
#ifdef _WIN32
    // Matches the operating_system vocabulary in schema/compatibility.yaml.
    return "Windows 11 x64";
#elif defined(__APPLE__)
    return "macOS";
#else
    return "Linux";
#endif
}

std::string read_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    std::ostringstream buf;
    buf << input.rdbuf();
    return buf.str();
}

}  // namespace

int run() {
    // Flush every line so the supervisor's port line is read promptly.
    std::cout << std::unitbuf;

    StdinBootstrap bootstrap;
    std::thread reader(stdin_reader, &bootstrap);

    std::string token;
    std::string matrix_path;
    {
        std::unique_lock<std::mutex> lock(bootstrap.mutex);
        bootstrap.cv.wait(lock, [&] {
            return (!bootstrap.token.empty() && !bootstrap.matrix_path.empty()) || bootstrap.done;
        });
        if (bootstrap.token.empty() || bootstrap.matrix_path.empty()) {
            std::cerr << "okaki-engine: stdin closed before TOKEN= and "
                         "MATRIX_PATH= were received\n";
            reader.detach();
            return 2;
        }
        token = bootstrap.token;
        matrix_path = bootstrap.matrix_path;
    }

    // Detect the local runtime stack (design §2.3 step 4). CUDA runtime and
    // cuBLASLt self-reporting land with the CUDA backend (M5); until then
    // they are empty, and the evaluator fails closed on them as expected.
    const gpu::NvmlProbeResult nvml = gpu::probe_nvml();
    core::DetectedRuntime detected;
    detected.gpu_uuid = nvml.gpu_uuid;
    detected.gpu_model = nvml.gpu_model;
    detected.driver_version = nvml.driver_version;
    detected.nvml_version = nvml.nvml_version;
    detected.compute_capability = nvml.compute_capability;
    detected.gpu_memory_bytes = nvml.total_memory_bytes;
    detected.engine_version = std::string(core::kVersion);
    detected.operating_system = operating_system_id();

    // Evaluate against the certified matrix; any failure (including an
    // unreadable or malformed file) settles into COMPAT_FAIL_CLOSED rather
    // than crashing or pretending to serve.
    EngineRuntimeState state;
    GenerationSlot slot;
    core::CompatMatrix matrix;
    std::string parse_error;
    const std::string yaml_text = read_file(matrix_path);
    if (yaml_text.empty() ||
        !core::parse_compat_matrix(yaml_text, &matrix, &parse_error)) {
        if (parse_error.empty()) {
            parse_error = "matrix file empty or unreadable";
        }
        state.settle(core::CompatDecision{
            core::CompatOutcome::FailClosed,
            "compat fail closed: " + parse_error,
            {},
        });
    } else {
        state.settle(core::evaluate_compat(matrix, detected));
    }

    grpc::ServerBuilder builder;
    int selected_port = 0;
    builder.AddListeningPort("127.0.0.1:0", grpc::InsecureServerCredentials(),
                             &selected_port);
    LifecycleServiceImpl lifecycle(&state, &slot, token);
    // diag-routes reporter (RT-OP-006): backend/kernels register their
    // selected routes here at load time; Health surfaces the snapshot.
    core::RouteReporter route_reporter;
    DiagnosticsServiceImpl diagnostics(&state, &route_reporter, token);
    // No weights are provisioned yet (model provisioning lands with a later
    // M5 PR); the null provider keeps generation fail-closed via kNoExecutor.
    InferenceServiceImpl inference(&slot, nullptr, token);
    builder.RegisterService(&lifecycle);
    builder.RegisterService(&diagnostics);
    builder.RegisterService(&inference);
    std::unique_ptr<grpc::Server> server(builder.BuildAndStart());
    if (server == nullptr || selected_port == 0) {
        std::cerr << "okaki-engine: failed to start gRPC server\n";
        reader.detach();
        return 1;
    }
    {
        std::lock_guard<std::mutex> lock(bootstrap.mutex);
        bootstrap.server = server.get();
        if (bootstrap.shutdown_requested) {
            server->Shutdown();
        }
    }

    std::cout << "OKAKI_BOUND_PORT=" << selected_port << "\n";
    std::cout.flush();

    server->Wait();
    reader.join();
    return 0;
}

int main() {
    // bugprone-exception-escape: any unexpected std exception must not reach
    // the CRT; the supervisor only ever sees clean exit codes.
    try {
        return run();
    } catch (const std::exception& error) {
        std::cerr << "okaki-engine: fatal: " << error.what() << "\n";
        return 1;
    }
}
