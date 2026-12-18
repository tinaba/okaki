#include "okaki/gpu/nvml_probe.h"

#include <mutex>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// Guarded: MSVC builds also define NOMINMAX project-wide (unity-build fix);
// an unguarded redefinition there trips warning C4005 under /WX.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace okaki::gpu {
namespace {

// Minimal ABI-compatible declarations (the engine never compiles against
// nvml.h; that would create a build-time driver dependency, PB-03 keeps the
// NVML coupling inside this file only).
using NvmlDevice = void*;
constexpr int kNvmlSuccess = 0;
constexpr int kTemperatureGpu = 0;

struct NvmlMemory {
    std::uint64_t total;
    std::uint64_t free;
    std::uint64_t used;
};

using InitFn = int (*)();
using DeviceGetHandleByIndexFn = int (*)(unsigned, NvmlDevice*);
using DeviceGetStringFn = int (*)(NvmlDevice, char*, unsigned);
using SystemGetStringFn = int (*)(char*, unsigned);
using DeviceGetMemoryInfoFn = int (*)(NvmlDevice, NvmlMemory*);
using DeviceGetTemperatureFn = int (*)(NvmlDevice, int, unsigned*);
using DeviceGetPowerUsageFn = int (*)(NvmlDevice, unsigned*);
using DeviceGetComputeCapabilityFn = int (*)(NvmlDevice, int*, int*);

void* load_library(const char* name) {
#ifdef _WIN32
    return reinterpret_cast<void*>(::LoadLibraryA(name));
#else
    return ::dlopen(name, RTLD_LAZY);
#endif
}

void* load_symbol(void* library, const char* name) {
#ifdef _WIN32
    return reinterpret_cast<void*>(::GetProcAddress(
        reinterpret_cast<HMODULE>(library), name));
#else
    return ::dlsym(library, name);
#endif
}

std::string read_fixed_string(int (*getter)(char*, unsigned)) {
    char buffer[64] = {};
    if (getter(buffer, sizeof(buffer)) != kNvmlSuccess) {
        return {};
    }
    return std::string(buffer);
}

std::string read_device_string(NvmlDevice device, DeviceGetStringFn getter) {
    char buffer[96] = {};
    if (getter(device, buffer, sizeof(buffer)) != kNvmlSuccess) {
        return {};
    }
    return std::string(buffer);
}

// Loaded once per process; a failed load is cached as unavailable.
struct NvmlRuntime {
    std::mutex mutex;
    bool attempted = false;
    bool loaded = false;
    void* library = nullptr;
    InitFn init = nullptr;
    DeviceGetHandleByIndexFn get_handle_by_index = nullptr;
    DeviceGetStringFn get_uuid = nullptr;
    DeviceGetStringFn get_name = nullptr;
    SystemGetStringFn get_driver_version = nullptr;
    DeviceGetMemoryInfoFn get_memory_info = nullptr;
    DeviceGetTemperatureFn get_temperature = nullptr;
    DeviceGetPowerUsageFn get_power_usage = nullptr;
    DeviceGetComputeCapabilityFn get_compute_capability = nullptr;
    std::string load_error;

    void attempt_load() {
        library = load_library(
#ifdef _WIN32
            "nvml.dll"
#else
            "libnvidia-ml.so.1"
#endif
        );
        if (library == nullptr) {
            load_error = "NVML library not loadable on this host";
            return;
        }
        init = reinterpret_cast<InitFn>(load_symbol(library, "nvmlInit_v2"));
        get_handle_by_index = reinterpret_cast<DeviceGetHandleByIndexFn>(
            load_symbol(library, "nvmlDeviceGetHandleByIndex_v2"));
        get_uuid =
            reinterpret_cast<DeviceGetStringFn>(load_symbol(library, "nvmlDeviceGetUUID"));
        get_name =
            reinterpret_cast<DeviceGetStringFn>(load_symbol(library, "nvmlDeviceGetName"));
        get_driver_version = reinterpret_cast<SystemGetStringFn>(
            load_symbol(library, "nvmlSystemGetDriverVersion"));
        get_memory_info = reinterpret_cast<DeviceGetMemoryInfoFn>(
            load_symbol(library, "nvmlDeviceGetMemoryInfo"));
        get_temperature = reinterpret_cast<DeviceGetTemperatureFn>(
            load_symbol(library, "nvmlDeviceGetTemperature"));
        get_power_usage = reinterpret_cast<DeviceGetPowerUsageFn>(
            load_symbol(library, "nvmlDeviceGetPowerUsage"));
        get_compute_capability = reinterpret_cast<DeviceGetComputeCapabilityFn>(
            load_symbol(library, "nvmlDeviceGetComputeCapability"));
        if (init == nullptr || get_handle_by_index == nullptr ||
            get_uuid == nullptr || get_driver_version == nullptr) {
            load_error = "NVML library is missing required symbols";
            return;
        }
        if (init() != kNvmlSuccess) {
            load_error = "nvmlInit failed (no NVIDIA driver state on this host)";
            return;
        }
        loaded = true;
    }
};

NvmlRuntime& runtime() {
    static NvmlRuntime instance;
    return instance;
}

void populate(NvmlRuntime& state, NvmlProbeResult* result) {
    NvmlDevice device = nullptr;
    if (state.get_handle_by_index(0, &device) != kNvmlSuccess) {
        result->init_error = "no GPU device visible through NVML";
        return;
    }
    result->gpu_uuid = read_device_string(device, state.get_uuid);
    if (state.get_name != nullptr) {
        result->gpu_model = read_device_string(device, state.get_name);
    }
    result->driver_version = read_fixed_string(state.get_driver_version);
    // NVML version itself: reported through nvmlSystemGetDriverVersion on
    // some stacks; keep a distinct field for the matrix comparison, filled
    // from the same value when NVML does not expose a separate one.
    result->nvml_version = result->driver_version;
    if (state.get_memory_info != nullptr) {
        NvmlMemory memory{};
        if (state.get_memory_info(device, &memory) == kNvmlSuccess) {
            result->total_memory_bytes = memory.total;
            result->free_memory_bytes = memory.free;
        }
    }
    if (state.get_temperature != nullptr) {
        unsigned temperature = 0;
        if (state.get_temperature(device, kTemperatureGpu, &temperature) ==
            kNvmlSuccess) {
            result->temperature_celsius = temperature;
        }
    }
    if (state.get_power_usage != nullptr) {
        unsigned power = 0;
        if (state.get_power_usage(device, &power) == kNvmlSuccess) {
            result->power_usage_milliwatts = power;
        }
    }
    if (state.get_compute_capability != nullptr) {
        int major = 0;
        int minor = 0;
        if (state.get_compute_capability(device, &major, &minor) == kNvmlSuccess) {
            result->compute_capability = std::to_string(major) + "." + std::to_string(minor);
        }
    }
}

}  // namespace

NvmlProbeResult probe_nvml() {
    NvmlProbeResult result;
    NvmlRuntime& state = runtime();
    std::lock_guard<std::mutex> lock(state.mutex);
    if (!state.attempted) {
        state.attempted = true;
        state.attempt_load();
    }
    if (!state.loaded) {
        result.init_error = state.load_error;
        return result;
    }
    result.available = true;
    populate(state, &result);
    return result;
}

}  // namespace okaki::gpu
