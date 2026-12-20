// Hybrid plan execution tests (PR-047, RT-MEM-002/006, AC-004): placement
// accounting, the no-per-token-weight-transfer guarantee, offloaded-layer
// reporting, CPU-kernel execution, and fail-closed behavior on backends
// without queued-copy support — all over the mock seam (no GPU required).
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/hybrid_executor.h"
#include "okaki/testing/mock_backend.h"

using okaki::backend::IBackend;
using okaki::backend::IDeviceBuffer;
using okaki::backend::IStream;
using okaki::backend::SeamError;
using okaki::core::HybridExecutor;
using okaki::core::HybridPlanSpec;
using okaki::core::PlacementClass;
using okaki::testing::MockBackend;

namespace {

constexpr std::size_t kFloats = 64;
constexpr std::size_t kLayerBytes = 1024;

HybridPlanSpec make_spec(std::uint32_t total, std::uint32_t gpu) {
  HybridPlanSpec spec;
  spec.total_layers = total;
  spec.gpu_layers = gpu;
  spec.weight_bytes_per_layer = kLayerBytes;
  spec.activation_floats = kFloats;
  return spec;
}

// silu(x) = x * sigmoid(x); the CPU-layer kernel body under test.
float silu(float x) { return x / (1.0f + std::exp(-x)); }

// A backend without queued-copy support: every async transfer fails closed
// with kUnsupported (the seam's default contract for such adapters).
class NoAsyncCopyBackend final : public MockBackend {
 public:
  SeamError enqueue_copy_host_to_device(const void* src, std::size_t bytes, IDeviceBuffer& dst,
                                        std::size_t dst_offset, IStream& copy_stream) noexcept override {
    (void)src; (void)bytes; (void)dst; (void)dst_offset; (void)copy_stream;
    return SeamError::kUnsupported;
  }
  SeamError enqueue_copy_device_to_host(const IDeviceBuffer& src, std::size_t src_offset, void* dst,
                                        std::size_t bytes, IStream& copy_stream) noexcept override {
    (void)src; (void)src_offset; (void)dst; (void)bytes; (void)copy_stream;
    return SeamError::kUnsupported;
  }
};

}  // namespace

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }

    // Invalid geometries fail closed at the boundary (config_valid).
    {
        HybridPlanSpec empty;
        assert(!empty.config_valid());
        HybridPlanSpec overrun = make_spec(4, 5);
        assert(!overrun.config_valid());
        HybridPlanSpec zero_weights = make_spec(4, 2);
        zero_weights.weight_bytes_per_layer = 0;
        assert(!zero_weights.config_valid());
        HybridPlanSpec zero_activation = make_spec(4, 2);
        zero_activation.activation_floats = 0;
        assert(!zero_activation.config_valid());
    }

    // Lifecycle gates: configure rejects invalid specs, and stepping or
    // placing before configuration is an invalid-state error.
    {
        MockBackend backend;
        assert(backend.initialize() == SeamError::kOk);
        HybridExecutor executor(backend);
        assert(!executor.configured());
        assert(executor.report_matches_plan() == false);
        float activation[kFloats] = {1.0f};
        assert(executor.run_step(activation) == SeamError::kInvalidState);
        assert(executor.place_weights(nullptr) == SeamError::kInvalidState);
        assert(executor.configure(make_spec(0, 0)) == SeamError::kInvalidArgument);
        assert(!executor.configured());
        assert(executor.configure(make_spec(4, 2)) == SeamError::kOk);
        assert(executor.configured());
        assert(executor.placement_class() == PlacementClass::kGpuRamHybrid);
        // run_step still refuses before placement.
        assert(executor.run_step(activation) == SeamError::kInvalidState);
        // A device-resident plan requires a weight source.
        assert(executor.place_weights(nullptr) == SeamError::kInvalidArgument);
    }

    // An uninitialized backend fails closed through every resource path.
    {
        MockBackend backend;  // initialize() never called
        HybridExecutor executor(backend);
        assert(executor.configure(make_spec(4, 2)) == SeamError::kOk);
        std::vector<std::uint8_t> weights(kLayerBytes * 2, 0);
        assert(executor.place_weights(weights.data()) == SeamError::kNotInitialized);
        float activation[kFloats] = {1.0f};
        // The placement gate trips before any backend call, so the error is
        // kInvalidState rather than kNotInitialized — still fail-closed.
        assert(executor.run_step(activation) == SeamError::kInvalidState);
    }

    // Hybrid plan (4 layers, 2 offloaded): load-time placement copies the
    // GPU prefix exactly once, per-token stepping never moves weights
    // (RT-MEM-001/002), activations ride the queued copy primitives, and the
    // reported offloaded count matches the plan (AC-004).
    {
        MockBackend backend;
        assert(backend.initialize() == SeamError::kOk);
        HybridExecutor executor(backend);
        assert(executor.configure(make_spec(4, 2)) == SeamError::kOk);
        std::vector<std::uint8_t> weights(kLayerBytes * 4, 0x42);
        assert(executor.place_weights(weights.data()) == SeamError::kOk);
        assert(executor.report().weight_bytes_transferred == kLayerBytes * 2);
        assert(backend.stats().host_to_device_bytes == kLayerBytes * 2);
        // Placement happens exactly once.
        assert(executor.place_weights(weights.data()) == SeamError::kInvalidState);

        std::vector<float> activation(kFloats, 1.0f);
        for (int step = 0; step < 3; ++step) {
            assert(executor.run_step(activation.data()) == SeamError::kOk);
        }
        // RT-MEM-002: the synchronous weight-transfer counter is untouched
        // by stepping — no per-token weight movement, in any form.
        assert(backend.stats().host_to_device_bytes == kLayerBytes * 2);
        assert(executor.report().weight_bytes_transferred == kLayerBytes * 2);
        // Three queued transfers per step: H2D in, D2H out, H2D restore.
        assert(backend.stats().queued_copy_ops == 9);
        assert(backend.stats().queued_device_to_host_bytes == 3 * kFloats * sizeof(float));
        assert(backend.stats().queued_host_to_device_bytes == 6 * kFloats * sizeof(float));
        // Observed execution matches the plan (AC-004).
        const auto& report = executor.report();
        assert(report.steps_executed == 3);
        assert(report.gpu_layers_executed == 2);
        assert(report.cpu_layers_executed == 2);
        assert(report.offloaded_layers == 2);
        assert(executor.report_matches_plan());
        // The CPU kernel genuinely ran: the caller's buffer carries the
        // post-CPU activation (two silu applications per step).
        float expected = 1.0f;
        for (int i = 0; i < 6; ++i) expected = silu(expected);
        assert(std::fabs(activation[0] - expected) < 1e-6f);
    }

    // Full-GPU plan: activations cross to the device only; nothing is
    // offloaded and no D2H transfer happens.
    {
        MockBackend backend;
        assert(backend.initialize() == SeamError::kOk);
        HybridExecutor executor(backend);
        assert(executor.configure(make_spec(4, 4)) == SeamError::kOk);
        assert(executor.placement_class() == PlacementClass::kFullGpu);
        std::vector<std::uint8_t> weights(kLayerBytes * 4, 0x42);
        assert(executor.place_weights(weights.data()) == SeamError::kOk);
        float activation[kFloats] = {1.0f};
        assert(executor.run_step(activation) == SeamError::kOk);
        assert(executor.run_step(activation) == SeamError::kOk);
        assert(backend.stats().host_to_device_bytes == kLayerBytes * 4);
        assert(backend.stats().queued_copy_ops == 2);
        assert(backend.stats().queued_device_to_host_bytes == 0);
        assert(executor.report().offloaded_layers == 0);
        assert(executor.report_matches_plan());
    }

    // CPU-only plan: nothing ever crosses the seam; the offloaded kernels run
    // directly on the caller's buffer.
    {
        MockBackend backend;
        assert(backend.initialize() == SeamError::kOk);
        HybridExecutor executor(backend);
        assert(executor.configure(make_spec(3, 0)) == SeamError::kOk);
        assert(executor.placement_class() == PlacementClass::kCpuOnly);
        // No device component: placement succeeds without a weight source.
        assert(executor.place_weights(nullptr) == SeamError::kOk);
        float activation[kFloats] = {2.0f};
        assert(executor.run_step(activation) == SeamError::kOk);
        assert(backend.stats().queued_copy_ops == 0);
        assert(backend.stats().host_to_device_bytes == 0);
        float expected = 2.0f;
        for (int i = 0; i < 3; ++i) expected = silu(expected);
        assert(std::fabs(activation[0] - expected) < 1e-6f);
        assert(executor.report().offloaded_layers == 3);
        assert(executor.report_matches_plan());
    }

    // Fail closed without silent degradation: a backend without queued-copy
    // support rejects the step with kUnsupported instead of falling back to
    // an unaccounted synchronous path.
    {
        NoAsyncCopyBackend backend;
        assert(backend.initialize() == SeamError::kOk);
        HybridExecutor executor(backend);
        assert(executor.configure(make_spec(4, 2)) == SeamError::kOk);
        std::vector<std::uint8_t> weights(kLayerBytes * 2, 0x42);
        // Load-time placement uses the synchronous primitive and still works.
        assert(executor.place_weights(weights.data()) == SeamError::kOk);
        float activation[kFloats] = {1.0f};
        assert(executor.run_step(activation) == SeamError::kUnsupported);
        assert(executor.report().steps_executed == 0);
        assert(!executor.report_matches_plan());
    }

    // Reconfiguring releases the prior placement and resets accounting.
    {
        MockBackend backend;
        assert(backend.initialize() == SeamError::kOk);
        {
            HybridExecutor executor(backend);
            assert(executor.configure(make_spec(4, 2)) == SeamError::kOk);
            std::vector<std::uint8_t> weights(kLayerBytes * 2, 0x42);
            assert(executor.place_weights(weights.data()) == SeamError::kOk);
            float activation[kFloats] = {1.0f};
            assert(executor.run_step(activation) == SeamError::kOk);
            assert(executor.configure(make_spec(3, 0)) == SeamError::kOk);
            assert(executor.report().steps_executed == 0);
            assert(executor.report().weight_bytes_transferred == 0);
            assert(!executor.report_matches_plan());
            assert(executor.placement_class() == PlacementClass::kCpuOnly);
            // The fresh spec is usable immediately.
            float cpu_activation[kFloats] = {1.0f};
            assert(executor.place_weights(nullptr) == SeamError::kOk);
            assert(executor.run_step(cpu_activation) == SeamError::kOk);
        }
        // The executor released every allocation before the mock's teardown.
    }

    // IBackend& must outlive the executor: destructor ordering here mirrors
    // every declaration above and must not trip the mock's leak abort.
    return 0;
}