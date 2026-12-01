// Runtime compatibility evaluation (design §2.3 step 4, RT-COMP-001/002,
// PR-018): the engine compares the detected driver/runtime stack against the
// machine-readable certified matrix and fails closed on any mismatch,
// including missing or pending-certified expected values. Pure logic: the
// YAML parse and the decision are unit-testable on machines without GPUs.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace okaki::core {

// What the engine detected about the local runtime. Empty fields mean
// "not detected"; the evaluator treats them as a mismatch (fail closed).
struct DetectedRuntime {
    std::string gpu_model;
    std::string gpu_uuid;
    std::string driver_version;
    std::string nvml_version;
    std::string compute_capability;  // e.g. "8.6"
    std::uint64_t gpu_memory_bytes = 0;
    std::string cuda_runtime_version;
    std::string cublaslt_version;
    std::string engine_version;
    std::string operating_system;
};

// One row of schema/compatibility.yaml entries.
struct CompatEntry {
    std::string id;
    std::string status;
    std::string gpu_model;
    std::string compute_capability;
    std::string operating_system;
    double gpu_memory_gb = 0.0;
    std::string driver_min;
    std::string driver_max;
    std::string cuda_runtime;
    std::string cublaslt;
    std::string nvml;
    std::string engine_version_min;
    std::string engine_version_max;
};

class CompatMatrix {
  public:
    const std::vector<CompatEntry>& entries() const { return entries_; }
    void add_entry(CompatEntry entry) { entries_.push_back(std::move(entry)); }

  private:
    std::vector<CompatEntry> entries_;
};

// Parses the matrix YAML (schema_version + entries). Returns false with a
// one-line `error` when the document is malformed.
bool parse_compat_matrix(const std::string& yaml_text, CompatMatrix* out,
                         std::string* error);

enum class CompatOutcome : std::uint8_t {
    Certified,
    FailClosed,
};

struct CompatDecision {
    CompatOutcome outcome = CompatOutcome::FailClosed;
    // Decision text (RT-COMP-004): always names the failing field with
    // detected vs expected values so operators can diagnose from status.
    std::string text;
    std::string entry_id;
};

// Evaluates `detected` against `matrix`. Fail-closed rules: no matching
// entry, non-certified or pending expected values, or any field mismatch.
CompatDecision evaluate_compat(const CompatMatrix& matrix,
                               const DetectedRuntime& detected);

}  // namespace okaki::core
