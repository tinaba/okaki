// Compatibility evaluator tests (PR-018, RT-COMP-001/002, M2 exit): the
// driver-spoofing fault corpus reproduces AC-002 fail-closed behavior
// without a GPU (pure matrix evaluation on injected detections).
#include <cstdio>
#include <stdexcept>
#include <string>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/compat_eval.h"

using okaki::core::CompatDecision;
using okaki::core::CompatMatrix;
using okaki::core::CompatOutcome;
using okaki::core::DetectedRuntime;
using okaki::core::evaluate_compat;
using okaki::core::parse_compat_matrix;

namespace {

// A fully certified row; the fields that matter for these tests.
constexpr const char* kCertifiedMatrix = R"(
schema_version: "0.1"
entries:
  - id: rtx3090-win11
    status: certified
    gpu_model: "NVIDIA GeForce RTX 3090"
    compute_capability: "8.6"
    gpu_memory_gb: 24
    operating_system: "Windows 11 x64"
    driver_min: "570.74"
    driver_max: "572.98"
    cuda_runtime: "12.6.77"
    cublaslt: "9.5.1"
    nvml: "570.74"
    engine_version_min: "0.1.0"
    engine_version_max: "0.2.0"
)";

// The production M2 skeleton: every version is pending-certified (A-3), so
// runtime work must stay closed.
constexpr const char* kPendingMatrix = R"(
schema_version: "0.1"
entries:
  - id: rtx3090-win11
    status: candidate
    gpu_model: "NVIDIA GeForce RTX 3090"
    compute_capability: "8.6"
    gpu_memory_gb: 24
    operating_system: "Windows 11 x64"
    driver_min: pending-certified-testing (A-3)
    driver_max: pending-certified-testing (A-3)
    cuda_runtime: pending-certified-testing (A-3)
    cublaslt: pending-certified-testing (A-3)
    nvml: pending-certified-testing (A-3)
    engine_version_min: pending-m2 (first engine build)
    engine_version_max: pending-m2 (first engine build)
)";

DetectedRuntime healthy_runtime() {
    DetectedRuntime detected;
    detected.gpu_model = "NVIDIA GeForce RTX 3090";
    detected.operating_system = "Windows 11 x64";
    detected.driver_version = "570.94";
    detected.nvml_version = "570.74";
    detected.compute_capability = "8.6";
    detected.gpu_memory_bytes = 24ULL * 1024ULL * 1024ULL * 1024ULL;
    detected.cuda_runtime_version = "12.6.77";
    detected.cublaslt_version = "9.5.1";
    detected.engine_version = "0.1.0";
    return detected;
}

bool load(const char* yaml_text, CompatMatrix* out) {
    std::string error;
    if (!parse_compat_matrix(yaml_text, out, &error)) {
        throw std::runtime_error(error);
    }
    return true;
}

}  // namespace

int run() {
    CompatMatrix certified;
    load(kCertifiedMatrix, &certified);
    assert(certified.entries().size() == 1);

    // AC-002 baseline: a matching certified combination is accepted.
    CompatDecision pass = evaluate_compat(certified, healthy_runtime());
    assert(pass.outcome == CompatOutcome::Certified);
    assert(pass.entry_id == "rtx3090-win11");

    // Driver spoofing corpus (M2 exit test): every below/above-range and
    // garbage detection fails closed, naming the detected value.
    const char* spoofed_drivers[] = {"100.0.0", "570.73", "572.99", "9999.999.99",
                                     "", "abc.def"};
    for (const char* spoofed : spoofed_drivers) {
        DetectedRuntime detected = healthy_runtime();
        detected.driver_version = spoofed;
        CompatDecision decision = evaluate_compat(certified, detected);
        assert(decision.outcome == CompatOutcome::FailClosed);
        assert(decision.text.find("compat fail closed") == 0);
        assert(decision.text.find("driver version detected") != std::string::npos);
        assert(decision.text.find(spoofed) != std::string::npos);
    }

    // NVML reporting a driver the matrix does not certify (the classic
    // post-Windows-update spoof) fails closed as well.
    {
        DetectedRuntime detected = healthy_runtime();
        detected.nvml_version = "123.45";
        CompatDecision decision = evaluate_compat(certified, detected);
        assert(decision.outcome == CompatOutcome::FailClosed);
        assert(decision.text.find("nvml version") != std::string::npos);
    }

    // CUDA / cuBLASLt version substitution fails closed.
    {
        DetectedRuntime detected = healthy_runtime();
        detected.cuda_runtime_version = "12.5.0";
        CompatDecision decision = evaluate_compat(certified, detected);
        assert(decision.outcome == CompatOutcome::FailClosed);
        assert(decision.text.find("cuda runtime version") != std::string::npos);
    }
    {
        DetectedRuntime detected = healthy_runtime();
        detected.cublaslt_version = "9.5.2";
        assert(evaluate_compat(certified, detected).outcome == CompatOutcome::FailClosed);
    }

    // Unknown GPU / OS combination has no entry and fails closed.
    {
        DetectedRuntime detected = healthy_runtime();
        detected.gpu_model = "NVIDIA GeForce GTX 750";
        CompatDecision decision = evaluate_compat(certified, detected);
        assert(decision.outcome == CompatOutcome::FailClosed);
        assert(decision.text.find("gpu_model+operating_system") != std::string::npos);
    }

    // Compute capability mismatch fails closed.
    {
        DetectedRuntime detected = healthy_runtime();
        detected.compute_capability = "9.0";
        CompatDecision decision = evaluate_compat(certified, detected);
        assert(decision.outcome == CompatOutcome::FailClosed);
        assert(decision.text.find("compute_capability") != std::string::npos);
    }

    // Less VRAM than certified fails closed; more is fine.
    {
        DetectedRuntime detected = healthy_runtime();
        detected.gpu_memory_bytes = 23ULL * 1024ULL * 1024ULL * 1024ULL;
        assert(evaluate_compat(certified, detected).outcome == CompatOutcome::FailClosed);
        detected.gpu_memory_bytes = 32ULL * 1024ULL * 1024ULL * 1024ULL;
        assert(evaluate_compat(certified, detected).outcome == CompatOutcome::Certified);
    }

    // Engine build outside the certified band fails closed.
    {
        DetectedRuntime detected = healthy_runtime();
        detected.engine_version = "0.3.0";
        assert(evaluate_compat(certified, detected).outcome == CompatOutcome::FailClosed);
    }

    // The production M2 candidate matrix keeps everything closed (RT-COMP-002).
    CompatMatrix pending;
    load(kPendingMatrix, &pending);
    CompatDecision held = evaluate_compat(pending, healthy_runtime());
    assert(held.outcome == CompatOutcome::FailClosed);
    assert(held.text.find("status is 'candidate'") != std::string::npos);

    // Malformed matrices are rejected at parse time, not at decision time.
    {
        CompatMatrix broken;
        std::string error;
        assert(!parse_compat_matrix("not: a-matrix: [", &broken, &error));
        assert(!error.empty());
        assert(!parse_compat_matrix("entries: []", &broken, &error));
        assert(error.find("no entries") != std::string::npos);
        assert(!parse_compat_matrix("schema_version: '0.1'", &broken, &error));
        assert(!error.empty());
    }
    return 0;
}

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }
    // Test main never lets exceptions escape (bugprone-exception-escape); a
    // malformed fixture is a hard failure with the message surfaced.
    try {
        return run();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "compat_eval_test: unexpected exception: %s\n", e.what());
        return 1;
    }
}
