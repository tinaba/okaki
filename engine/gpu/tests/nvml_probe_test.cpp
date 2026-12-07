// NVML probe tests (PR-017, PB-03): the probe never aborts on hosts without
// NVML and reports a stable cached outcome across calls. On the certified
// RTX 3090 runner (A-3) the same test asserts populated fields.
// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/gpu/nvml_probe.h"

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }
    okaki::gpu::NvmlProbeResult first = okaki::gpu::probe_nvml();
    okaki::gpu::NvmlProbeResult second = okaki::gpu::probe_nvml();

    // Cached decision is stable: repeated probes agree on availability.
    assert(first.available == second.available);

    if (!first.available) {
        // Every CI/dev host lands here: a clean, explained unavailability
        // (the engine then fails closed in the compatibility gate).
        assert(!first.init_error.empty());
        assert(first.gpu_uuid.empty());
        return 0;
    }

    // NVML-backed host (certified runner): core identity fields populated.
    assert(second.available);
    assert(!first.gpu_uuid.empty());
    assert(!first.driver_version.empty());
    assert(first.total_memory_bytes > 0);
    return 0;
}
