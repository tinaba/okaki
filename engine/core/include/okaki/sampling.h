// Sampling (design §3.2 `sample`, §7.3; RT-API-008): temperature / top-k /
// top-p over a logits row, with an optional hard constraint mask fed by the
// constrained-decoding machine (json_constraint.h). Fail closed: parameters
// outside the documented ranges latch the sampler shut instead of clamping,
// and a row with no admissible token is an explicit error, never a silent
// fallback to uniform or greedy. Vendor-neutral: logits are plain floats; the
// backend adapter produces them.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace okaki::core {

// Request-time sampling geometry, carried by the inference request (proto
// `temperature` / `top_k` / `top_p`). Validation is fail closed:
//   temperature in [0, 2]  (0 selects greedy, exactly, no sampling)
//   top_k        0 disables top-k truncation
//   top_p        in (0, 1] (1 disables nucleus filtering)
// NaN and infinity are invalid in every field.
struct SamplingParams {
    float temperature = 0.0f;
    std::uint32_t top_k = 0;
    float top_p = 1.0f;
    // Seed of the first-party PRNG (OD-9 precedent: a fixed published
    // algorithm implemented in-tree, reproducible from the seed alone).
    std::uint64_t seed = 0x9E3779B97F4A7C15ULL;
};

enum class SamplingStatus : std::uint8_t {
    Ok,
    InvalidParams,   // construction-time validation failed; sampler is latched
    NoValidToken,    // every candidate was masked out or the row is unusable
    InvalidRow,      // null logits or a zero vocabulary size
};

struct SampleResult {
    SamplingStatus status = SamplingStatus::InvalidParams;
    // Chosen vocabulary index (only meaningful when status == Ok).
    std::uint32_t token = 0;
    // Registry code name on failure, empty on success. A fully masked-out row
    // reports OKK-SRV-CONSTRAINT-REJECTED (the constraint admits nothing);
    // latched parameters report OKK-SRV-SAMPLE-INVALID; an unusable row is an
    // internal misuse with no client-facing code.
    std::string error_code;
};

class Sampler {
public:
    // Latches InvalidParams when the parameters are outside the documented
    // ranges; every later sample() then fails closed with the same status.
    explicit Sampler(SamplingParams params);

    const SamplingParams& params() const noexcept { return params_; }
    bool latched() const noexcept { return latched_; }

    // Samples one token id from `logits` (length `vocab_size`). When
    // `allowed` is non-null it must have `vocab_size` entries and a zero
    // entry forbids that token unconditionally (constrained decode); a row
    // whose admissible set is empty fails with NoValidToken. The result is a
    // pure function of (params incl. seed, logits, mask) and the call count -
    // no clock, no thread state (RT-QI determinism discipline).
    SampleResult sample(const float* logits, std::size_t vocab_size,
                        const std::uint8_t* allowed = nullptr) const;

private:
    // splitmix64 round, then a 53-bit uniform double in [0, 1).
    std::uint64_t next_state_() const noexcept;
    mutable std::uint64_t rng_state_ = 0;

    SamplingParams params_;
    bool latched_ = false;
};

}  // namespace okaki::core