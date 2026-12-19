// Sampling tests (PR-048, RT-API-008): determinism, greedy, truncation,
// nucleus, mask enforcement, and the fail-closed parameter/row surfaces.
#include "okaki/sampling.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <limits>

#include "okaki/testing/assert_liveness.h"

using okaki::core::SampleResult;
using okaki::core::SamplingParams;
using okaki::core::SamplingStatus;
using okaki::core::Sampler;

namespace {

constexpr float kRow[] = {0.1f, 2.0f, -0.5f, 3.0f, 0.0f, 1.0f, -1.0f, 0.5f};
constexpr std::size_t kRowSize = sizeof(kRow) / sizeof(kRow[0]);

}  // namespace

int main() {
    if (okaki::testing::guard_assertions_are_live() != 0) {
        return 1;
    }

    // Determinism: identical (params incl. seed, row) yields an identical
    // token sequence on two independent samplers (RT-QI discipline: no clock,
    // no thread state).
    {
        SamplingParams params;
        params.temperature = 0.8f;
        params.seed = 42;
        Sampler a(params);
        Sampler b(params);
        for (int i = 0; i < 20; ++i) {
            const SampleResult ra = a.sample(kRow, kRowSize);
            const SampleResult rb = b.sample(kRow, kRowSize);
            assert(ra.status == SamplingStatus::Ok);
            assert(rb.status == SamplingStatus::Ok);
            assert(ra.token == rb.token);
        }
    }

    // Temperature 0 is exactly greedy: argmax with lowest-index tie-break.
    {
        SamplingParams params;
        params.temperature = 0.0f;
        Sampler s(params);
        const float row[4] = {1.0f, 3.0f, 3.0f, 0.0f};
        assert(s.sample(row, 4).token == 1);
        const float row2[3] = {-5.0f, -9.0f, -9.0f};
        assert(s.sample(row2, 3).token == 0);  // -5 > -9: the max is the leader
    }

    // top_k = 1 collapses sampling onto the argmax at any temperature.
    {
        SamplingParams params;
        params.temperature = 1.5f;
        params.top_k = 1;
        params.seed = 7;
        Sampler s(params);
        for (int i = 0; i < 10; ++i) {
            assert(s.sample(kRow, kRowSize).token == 3);
        }
    }

    // The constraint mask is absolute: masked-out tokens are never drawn.
    {
        SamplingParams params;
        params.temperature = 1.0f;
        params.seed = 3;
        Sampler s(params);
        const std::uint8_t mask[kRowSize] = {0, 0, 0, 1, 0, 0, 0, 0};
        for (int i = 0; i < 20; ++i) {
            const SampleResult r = s.sample(kRow, kRowSize, mask);
            assert(r.status == SamplingStatus::Ok);
            assert(r.token == 3);
        }
    }

    // Nucleus: a leader carrying more than top_p of the mass isolates the
    // nucleus to the leader alone.
    {
        SamplingParams params;
        params.temperature = 1.0f;
        params.top_p = 0.5f;
        params.seed = 11;
        Sampler s(params);
        const float row[3] = {10.0f, 0.0f, 0.0f};
        for (int i = 0; i < 10; ++i) {
            assert(s.sample(row, 3).token == 0);
        }
    }

    // Out-of-range parameters latch the sampler shut: every later call fails
    // closed with the registry code, never clamps, never recovers.
    {
        const float bad_temperatures[] = {2.5f, -0.1f, std::numeric_limits<float>::infinity(),
                                          std::numeric_limits<float>::quiet_NaN()};
        for (float t : bad_temperatures) {
            SamplingParams params;
            params.temperature = t;
            Sampler s(params);
            assert(s.latched());
            const SampleResult r = s.sample(kRow, kRowSize);
            assert(r.status == SamplingStatus::InvalidParams);
            assert(r.error_code == "OKK-SRV-SAMPLE-INVALID");
        }
        const float bad_nucleus[] = {0.0f, -0.5f, 1.2f, std::numeric_limits<float>::quiet_NaN()};
        for (float p : bad_nucleus) {
            SamplingParams params;
            params.temperature = 0.7f;
            params.top_p = p;
            Sampler s(params);
            assert(s.latched());
            assert(s.sample(kRow, kRowSize).status == SamplingStatus::InvalidParams);
        }
        // The documented boundary values are valid, not latched.
        SamplingParams low;
        low.temperature = 0.0f;
        low.top_p = 0.0f + 0.0001f;
        assert(!Sampler(low).latched());
        SamplingParams high;
        high.temperature = 2.0f;
        high.top_p = 1.0f;
        assert(!Sampler(high).latched());
    }

    // A fully masked row fails closed with the constraint-rejection code.
    {
        Sampler s(SamplingParams{});
        const float row[2] = {1.0f, 2.0f};
        const std::uint8_t mask[2] = {0, 0};
        const SampleResult r = s.sample(row, 2, mask);
        assert(r.status == SamplingStatus::NoValidToken);
        assert(r.error_code == "OKK-SRV-CONSTRAINT-REJECTED");
    }

    // An unusable row is internal misuse: NoValidToken/InvalidRow without a
    // client-facing code.
    {
        Sampler s(SamplingParams{});
        assert(s.sample(nullptr, 0).status == SamplingStatus::InvalidRow);
        const float row[2] = {1.0f, 2.0f};
        assert(s.sample(row, 0).status == SamplingStatus::InvalidRow);
        assert(s.sample(nullptr, 2).status == SamplingStatus::InvalidRow);
    }

    // Non-finite logits are dropped from the candidate set, not propagated:
    // with one finite entry left, that entry is the only possible draw.
    {
        SamplingParams params;
        params.temperature = 1.0f;
        params.seed = 5;
        Sampler s(params);
        const float row[3] = {std::numeric_limits<float>::quiet_NaN(), 2.0f,
                              std::numeric_limits<float>::infinity()};
        for (int i = 0; i < 5; ++i) {
            const SampleResult r = s.sample(row, 3);
            assert(r.status == SamplingStatus::Ok);
            assert(r.token == 1);
        }
    }

    return 0;
}