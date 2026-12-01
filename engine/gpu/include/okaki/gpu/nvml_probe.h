// NVML probe (design §2.3 step 4, PB-03): the engine process is the sole
// NVML owner. NVML is loaded dynamically (LoadLibraryA on Windows, dlopen
// elsewhere) so the engine binary starts and reports state on hosts without
// an NVIDIA driver installed; an unloaded NVML is reported as unavailable,
// and the compatibility evaluator fails closed on the empty detections.
#pragma once

#include <cstdint>
#include <string>

namespace okaki::gpu {

struct NvmlProbeResult {
    bool available = false;
    std::string init_error;  // Populated when available == false.
    std::string gpu_uuid;
    std::string gpu_model;
    std::string driver_version;
    std::string nvml_version;
    std::string compute_capability;  // e.g. "8.6"
    std::uint64_t total_memory_bytes = 0;
    std::uint64_t free_memory_bytes = 0;
    std::uint32_t temperature_celsius = 0;
    std::uint32_t power_usage_milliwatts = 0;
};

// Loads NVML on first use and caches the handle; probes the first GPU
// device. Thread-safe. Never aborts the process when NVML is missing.
NvmlProbeResult probe_nvml();

}  // namespace okaki::gpu
