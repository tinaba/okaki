#include "okaki/hybrid_executor.h"

#include <cstring>
#include <new>
#include <utility>

#include "okaki/kernels/activation.h"

namespace okaki::core {

namespace {

// The CPU layer body: the portable activation kernel (compiled for the
// host's AVX2 baseline) runs in place on the host-resident activation.
// Kernel failures are reported, never swallowed (fail-closed).
backend::SeamError run_cpu_layer(float* activation, std::size_t floats) noexcept {
  const kernels::KernelStatus status =
      kernels::activation_silu(activation, activation, floats);
  if (status != kernels::KernelStatus::kOk) {
    return backend::SeamError::kInternal;
  }
  return backend::SeamError::kOk;
}

}  // namespace

HybridExecutor::HybridExecutor(backend::IBackend& backend) noexcept : backend_(backend) {}

HybridExecutor::~HybridExecutor() { release_resources(); }

void HybridExecutor::release_resources() noexcept {
  if (device_weights_) backend_.free_device(device_weights_);
  if (device_activation_) backend_.free_device(device_activation_);
  if (staging_) backend_.free_pinned(staging_);
  // Streams and events free with their owning pointers.
  compute_stream_.reset();
  copy_stream_.reset();
  transfer_event_.reset();
  configured_ = false;
  weights_placed_ = false;
}

backend::SeamError HybridExecutor::configure(HybridPlanSpec spec) noexcept {
  if (!spec.config_valid()) return backend::SeamError::kInvalidArgument;
  release_resources();
  spec_ = spec;
  report_ = HybridExecutionReport{};
  configured_ = true;
  return backend::SeamError::kOk;
}

backend::SeamError HybridExecutor::ensure_resources() noexcept {
  if (!configured_) return backend::SeamError::kInvalidState;
  if (!compute_stream_) {
    backend::SeamError error = backend_.create_stream(compute_stream_);
    if (error != backend::SeamError::kOk) return error;
  }
  if (!copy_stream_) {
    backend::SeamError error = backend_.create_stream(copy_stream_);
    if (error != backend::SeamError::kOk) return error;
  }
  if (!transfer_event_) {
    backend::SeamError error = backend_.create_event(transfer_event_);
    if (error != backend::SeamError::kOk) return error;
  }
  // A CPU-only plan needs no device residency and no transfer staging: its
  // weights and activation stay host-resident for the whole run.
  if (spec_.gpu_layers > 0 && !device_activation_) {
    backend::SeamError error =
        backend_.allocate_device(spec_.device_index, spec_.activation_bytes(), device_activation_);
    if (error != backend::SeamError::kOk) return error;
  }
  const bool needs_staging = spec_.gpu_layers > 0 && spec_.gpu_layers < spec_.total_layers;
  if (needs_staging && !staging_) {
    backend::SeamError error = backend_.allocate_pinned(spec_.activation_bytes(), staging_);
    if (error != backend::SeamError::kOk) return error;
  }
  return backend::SeamError::kOk;
}

backend::SeamError HybridExecutor::place_weights(const void* host_weights) noexcept {
  if (!configured_) return backend::SeamError::kInvalidState;
  if (weights_placed_) return backend::SeamError::kInvalidState;
  const backend::SeamError ready = ensure_resources();
  if (ready != backend::SeamError::kOk) return ready;
  if (spec_.gpu_layers == 0) {
    // CPU-only placement: nothing to move (RT-MEM-002 — and RT-MEM-001 has
    // no device component to place).
    weights_placed_ = true;
    return backend::SeamError::kOk;
  }
  if (host_weights == nullptr) return backend::SeamError::kInvalidArgument;
  const std::size_t bytes =
      static_cast<std::size_t>(spec_.gpu_layers) * spec_.weight_bytes_per_layer;
  if (!device_weights_) {
    const backend::SeamError allocated =
        backend_.allocate_device(spec_.device_index, bytes, device_weights_);
    if (allocated != backend::SeamError::kOk) return allocated;
  }
  // Synchronous load-time copy: the only weight transfer in the executor's
  // lifetime (RT-MEM-001); per-token weight movement never happens (RT-MEM-002).
  const backend::SeamError copied =
      backend_.copy_host_to_device(host_weights, bytes, *device_weights_, 0);
  if (copied != backend::SeamError::kOk) return copied;
  weights_placed_ = true;
  report_.weight_bytes_transferred += bytes;
  return backend::SeamError::kOk;
}

backend::SeamError HybridExecutor::transfer_host_to_device(const float* src) noexcept {
  const backend::SeamError copied = backend_.enqueue_copy_host_to_device(
      src, spec_.activation_bytes(), *device_activation_, 0, *copy_stream_);
  if (copied != backend::SeamError::kOk) return copied;
  const backend::SeamError recorded = transfer_event_->record(*copy_stream_);
  if (recorded != backend::SeamError::kOk) return recorded;
  const backend::SeamError waited = transfer_event_->synchronize();
  if (waited != backend::SeamError::kOk) return waited;
  report_.activation_bytes_transferred += spec_.activation_bytes();
  return backend::SeamError::kOk;
}

// Fills the pinned staging buffer with the device-resident activation; the
// CPU segment then consumes staging in place and the final output is copied
// back to the caller's buffer host-side (no second device transfer).
backend::SeamError HybridExecutor::transfer_device_to_host() noexcept {
  const backend::SeamError copied = backend_.enqueue_copy_device_to_host(
      *device_activation_, 0, staging_->data(), spec_.activation_bytes(), *copy_stream_);
  if (copied != backend::SeamError::kOk) return copied;
  const backend::SeamError recorded = transfer_event_->record(*copy_stream_);
  if (recorded != backend::SeamError::kOk) return recorded;
  const backend::SeamError waited = transfer_event_->synchronize();
  if (waited != backend::SeamError::kOk) return waited;
  report_.activation_bytes_transferred += spec_.activation_bytes();
  return backend::SeamError::kOk;
}

backend::SeamError HybridExecutor::run_step(float* activation_host) noexcept {
  if (!configured_) return backend::SeamError::kInvalidState;
  if (!weights_placed_) return backend::SeamError::kInvalidState;
  if (activation_host == nullptr) return backend::SeamError::kInvalidArgument;
  const backend::SeamError ready = ensure_resources();
  if (ready != backend::SeamError::kOk) return ready;

  const std::size_t floats = spec_.activation_floats;
  std::uint32_t gpu_executed = 0;
  std::uint32_t cpu_executed = 0;

  if (spec_.gpu_layers > 0) {
    // The canonical activation lives in the caller's host buffer; move it to
    // the device-resident copy before the GPU segment.
    const backend::SeamError uploaded = transfer_host_to_device(activation_host);
    if (uploaded != backend::SeamError::kOk) return uploaded;
    gpu_executed = spec_.gpu_layers;
  }

  if (spec_.gpu_layers < spec_.total_layers) {
    if (spec_.gpu_layers > 0) {
      // GPU→CPU boundary: the activation crosses to pinned staging on the
      // copy stream so the CPU segment can consume it.
      const backend::SeamError downloaded = transfer_device_to_host();
      if (downloaded != backend::SeamError::kOk) return downloaded;
    }
    float* working = staging_ ? static_cast<float*>(staging_->data()) : activation_host;
    for (std::uint32_t layer = spec_.gpu_layers; layer < spec_.total_layers; ++layer) {
      const backend::SeamError ran = run_cpu_layer(working, floats);
      if (ran != backend::SeamError::kOk) return ran;
      cpu_executed += 1;
    }
    if (staging_) {
      // The caller's buffer carries the final (post-CPU) output.
      std::memcpy(activation_host, working, spec_.activation_bytes());
      // Restore the device-resident activation for the next step's GPU
      // segment.
      const backend::SeamError restored = transfer_host_to_device(working);
      if (restored != backend::SeamError::kOk) return restored;
    }
  }

  report_.gpu_layers_executed = gpu_executed;
  report_.cpu_layers_executed = cpu_executed;
  report_.offloaded_layers = cpu_executed;
  report_.steps_executed += 1;
  return backend::SeamError::kOk;
}

bool HybridExecutor::report_matches_plan() const noexcept {
  if (!configured_ || report_.steps_executed == 0) return false;
  return report_.gpu_layers_executed == spec_.gpu_layers &&
         report_.cpu_layers_executed == spec_.total_layers - spec_.gpu_layers &&
         report_.offloaded_layers == spec_.total_layers - spec_.gpu_layers;
}

}  // namespace okaki::core