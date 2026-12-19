#include "okaki/sampling.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <utility>
#include <vector>

namespace okaki::core {

namespace {

constexpr double kEpsilon = 1e-12;
// splitmix64 constants (public-domain algorithm, implemented first-party per
// the OD-9 precedent).
constexpr std::uint64_t kMixGamma = 0x9E3779B97F4A7C15ULL;
constexpr std::uint64_t kMixOdd1 = 0xBF58476D1CE4E5B9ULL;
constexpr std::uint64_t kMixOdd2 = 0x94D049BB133111EBULL;

// Descending probability, ties broken by ascending index: the comparator that
// makes truncation and nucleus selection a pure function of the row.
bool preferred(double a, std::size_t ia, double b, std::size_t ib) {
    if (a != b) {
        return a > b;
    }
    return ia < ib;
}

}  // namespace

Sampler::Sampler(SamplingParams params) : params_(params) {
    const bool temp_ok = !std::isnan(params_.temperature) && params_.temperature >= 0.0f &&
                         params_.temperature <= 2.0f;
    const bool nucleus_ok = !std::isnan(params_.top_p) && params_.top_p > 0.0f && params_.top_p <= 1.0f;
    latched_ = !(temp_ok && nucleus_ok);
    rng_state_ = params_.seed;
}

std::uint64_t Sampler::next_state_() const noexcept {
    std::uint64_t state = rng_state_ + kMixGamma;
    rng_state_ = state;
    std::uint64_t z = state;
    z = (z ^ (z >> 30)) * kMixOdd1;
    z = (z ^ (z >> 27)) * kMixOdd2;
    return z ^ (z >> 31);
}

SampleResult Sampler::sample(const float* logits, std::size_t vocab_size,
                             const std::uint8_t* allowed) const {
    if (latched_) {
        return {SamplingStatus::InvalidParams, 0, "OKK-SRV-SAMPLE-INVALID"};
    }
    if (logits == nullptr || vocab_size == 0) {
        return {SamplingStatus::InvalidRow, 0, ""};
    }

    // Candidate set: masked-out entries are inadmissible; a non-finite logit
    // is dropped rather than propagated (NaN in softmax is not a token).
    std::vector<double> probs;
    std::vector<std::size_t> ids;
    probs.reserve(vocab_size);
    ids.reserve(vocab_size);
    for (std::size_t i = 0; i < vocab_size; ++i) {
        if (allowed != nullptr && allowed[i] == 0) {
            continue;
        }
        const double value = static_cast<double>(logits[i]);
        if (!std::isfinite(value)) {
            continue;
        }
        probs.push_back(value);
        ids.push_back(i);
    }
    if (probs.empty()) {
        if (allowed != nullptr) {
            // The constraint admits nothing (or the admitted slots are all
            // unusable): fail closed, the caller reports a constraint rejection.
            return {SamplingStatus::NoValidToken, 0, "OKK-SRV-CONSTRAINT-REJECTED"};
        }
        return {SamplingStatus::NoValidToken, 0, ""};
    }

    // Greedy: temperature exactly 0 is argmax with lowest-index tie-break.
    if (params_.temperature == 0.0f) {
        std::size_t best = 0;
        for (std::size_t i = 1; i < probs.size(); ++i) {
            if (preferred(probs[i], ids[i], probs[best], ids[best])) {
                best = i;
            }
        }
        return {SamplingStatus::Ok, static_cast<std::uint32_t>(ids[best]), ""};
    }

    // Temperature scaling, then softmax over the admissible entries.
    const double scale = 1.0 / static_cast<double>(params_.temperature);
    double max_value = probs[0];
    for (double p : probs) {
        max_value = std::max(max_value, p);
    }
    double sum = 0.0;
    for (std::size_t i = 0; i < probs.size(); ++i) {
        probs[i] = std::exp((probs[i] - max_value) * scale);
        sum += probs[i];
    }
    if (!(sum > 0.0) || !std::isfinite(sum)) {
        return {SamplingStatus::NoValidToken, 0, ""};
    }
    for (double& p : probs) {
        p /= sum;
    }

    // Top-k truncation (descending probability, ties by index).
    if (params_.top_k > 0 && probs.size() > params_.top_k) {
        const std::size_t keep = params_.top_k;
        std::vector<std::size_t> order(probs.size());
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            return preferred(probs[a], ids[a], probs[b], ids[b]);
        });
        std::vector<double> kept_p;
        std::vector<std::size_t> kept_ids;
        kept_p.reserve(keep);
        kept_ids.reserve(keep);
        for (std::size_t i = 0; i < keep; ++i) {
            kept_p.push_back(probs[order[i]]);
            kept_ids.push_back(ids[order[i]]);
        }
        probs.swap(kept_p);
        ids.swap(kept_ids);
    }

    // Nucleus (top-p): keep the smallest descending-probability prefix whose
    // cumulative mass reaches top_p; always keep at least the leader.
    if (params_.top_p < 1.0f && probs.size() > 1) {
        std::vector<std::size_t> order(probs.size());
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
            return preferred(probs[a], ids[a], probs[b], ids[b]);
        });
        const double target = static_cast<double>(params_.top_p);
        double cumulative = 0.0;
        std::size_t cut = order.size() - 1;
        for (std::size_t i = 0; i < order.size(); ++i) {
            cumulative += probs[order[i]];
            if (cumulative >= target - kEpsilon) {
                cut = i;
                break;
            }
        }
        std::vector<double> kept_p;
        std::vector<std::size_t> kept_ids;
        kept_p.reserve(cut + 1);
        kept_ids.reserve(cut + 1);
        for (std::size_t i = 0; i <= cut; ++i) {
            kept_p.push_back(probs[order[i]]);
            kept_ids.push_back(ids[order[i]]);
        }
        probs.swap(kept_p);
        ids.swap(kept_ids);
    }

    // Draw from the (renormalised) retained distribution.
    sum = 0.0;
    for (double p : probs) {
        sum += p;
    }
    if (!(sum > 0.0)) {
        return {SamplingStatus::NoValidToken, 0, ""};
    }
    // 53 random bits as an exact double (2^53 mantissa boundary); the cast
    // is explicit to keep the widening/narrowing intent unambiguous.
    const double draw = static_cast<double>(static_cast<std::uint64_t>(next_state_()) >> 11) *
                        (1.0 / 9007199254740992.0);
    double cumulative = 0.0;
    for (std::size_t i = 0; i < probs.size(); ++i) {
        cumulative += probs[i] / sum;
        if (draw < cumulative) {
            return {SamplingStatus::Ok, static_cast<std::uint32_t>(ids[i]), ""};
        }
    }
    // Floating-point drift guard: the last retained token absorbs the tail.
    return {SamplingStatus::Ok, static_cast<std::uint32_t>(ids.back()), ""};
}

}  // namespace okaki::core