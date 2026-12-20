// Hybrid plan execution (PR-047; design §7.2 step loop and §4.2, RT-MEM-002/006,
// AC-004): vendor-neutral orchestration of a GPU/RAM split placement over the
// backend seam.
//
// Placement is the contiguous prefix scheme the admission planner selects:
// layers [0, gpu_layers) are device-resident, layers [gpu_layers,
// total_layers) are offloaded (CPU-resident) and execute in place on the
// CPU kernels. Device-resident weights are copied to the device exactly
// once at load time; offloaded weights never move — there is no implicit
// per-token weight transfer (RT-MEM-002).
//
// Activation transfers ride a dedicated copy stream (pinned staging) so the
// runtime can overlap CPU-layer compute with transfers on real hardware; on
// backends without queued-copy support the executor fails closed with
// SeamError::kUnsupported — it never degrades to a silent synchronous path.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "okaki/backend/seam.h"

namespace okaki::core {

/// Runtime placement class derived from the layer geometry. The control-plane
/// admission plan classifies the same geometry as `FULL_GPU` /
/// `GPU_RAM_HYBRID` / `CPU_RAM`; `report_matches_plan()` ties the observed
/// execution back to that classification (AC-004).
enum class PlacementClass : std::uint8_t {
  kFullGpu = 0,
  kGpuRamHybrid,
  kCpuOnly,
};

/// The engine-side view of the accepted placement. `gpu_layers` counts the
/// device-resident prefix; the remaining layers are offloaded to the CPU.
struct HybridPlanSpec {
  std::uint32_t total_layers = 0;
  std::uint32_t gpu_layers = 0;
  std::size_t weight_bytes_per_layer = 0;
  /// fp32 element count of one activation vector.
  std::size_t activation_floats = 0;
  std::uint32_t device_index = 0;

  bool config_valid() const noexcept {
    return total_layers >= 1 && gpu_layers <= total_layers && weight_bytes_per_layer > 0 &&
           activation_floats > 0;
  }

  PlacementClass placement_class() const noexcept {
    if (gpu_layers == 0) return PlacementClass::kCpuOnly;
    if (gpu_layers == total_layers) return PlacementClass::kFullGpu;
    return PlacementClass::kGpuRamHybrid;
  }

  std::size_t activation_bytes() const noexcept { return activation_floats * sizeof(float); }
};

/// Observed execution facts (RT-MEM-006 offloaded-layer reporting). Layer
/// counts describe the most recent completed step; byte counters and the step
/// count are cumulative over the executor's lifetime.
struct HybridExecutionReport {
  std::uint32_t gpu_layers_executed = 0;
  std::uint32_t cpu_layers_executed = 0;
  /// Layers observed executing off-device (CPU-resident weights) in the most
  /// recent step; this is the count that must match the plan (AC-004).
  std::uint32_t offloaded_layers = 0;
  std::uint64_t steps_executed = 0;
  /// Weight bytes moved during load-time placement only (RT-MEM-002: this
  /// value never grows during stepping).
  std::size_t weight_bytes_transferred = 0;
  /// Activation bytes moved through the queued copy primitives.
  std::size_t activation_bytes_transferred = 0;
};

class HybridExecutor {
 public:
  explicit HybridExecutor(backend::IBackend& backend) noexcept;
  // Frees the device buffers, pinned staging, streams, and event back through
  // the backend, so `backend` must outlive the executor.
  ~HybridExecutor();

  HybridExecutor(const HybridExecutor&) = delete;
  HybridExecutor& operator=(const HybridExecutor&) = delete;

  /// Validate and adopt a placement. Reconfiguring releases prior resources
  /// and resets the report: accounting always describes the active spec.
  backend::SeamError configure(HybridPlanSpec spec) noexcept;

  bool configured() const noexcept { return configured_; }
  const HybridPlanSpec& spec() const noexcept { return spec_; }
  PlacementClass placement_class() const noexcept { return spec_.placement_class(); }

  /// Load-time weight placement (RT-MEM-001): copies the device-resident
  /// prefix's weights to the device exactly once, synchronously. `host_weights`
  /// must hold `gpu_layers * weight_bytes_per_layer` bytes; a CPU-only plan
  /// copies nothing. Offloaded weights stay host-resident for their whole
  /// lifetime (RT-MEM-002).
  backend::SeamError place_weights(const void* host_weights) noexcept;

  /// Execute one decode step over `activation_host` (`activation_floats`
  /// fp32 values): device layers execute on the compute stream, offloaded
  /// layers run the CPU kernels on the activation in place, and segment
  /// transitions move activations through pinned staging on the copy stream.
  backend::SeamError run_step(float* activation_host) noexcept;

  const HybridExecutionReport& report() const noexcept { return report_; }

  /// True when the observed layer counts match the configured spec — the
  /// runtime evidence for "reported offloaded layers match observed
  /// execution" (AC-004). False until at least one step completed.
  bool report_matches_plan() const noexcept;

 private:
  backend::SeamError ensure_resources() noexcept;
  void release_resources() noexcept;
  backend::SeamError transfer_host_to_device(const float* src) noexcept;
  backend::SeamError transfer_device_to_host() noexcept;

  backend::IBackend& backend_;
  HybridPlanSpec spec_{};
  bool configured_ = false;
  bool weights_placed_ = false;
  std::unique_ptr<backend::IStream> compute_stream_;
  std::unique_ptr<backend::IStream> copy_stream_;
  std::unique_ptr<backend::IEvent> transfer_event_;
  std::unique_ptr<backend::IDeviceBuffer> device_weights_;
  std::unique_ptr<backend::IDeviceBuffer> device_activation_;
  std::unique_ptr<backend::IPinnedBuffer> staging_;
  HybridExecutionReport report_{};
};

}  // namespace okaki::core