// Single-slot generation gating and greedy streaming (PR-041, RT-SRV-001
// partial / RT-COMP-007). Exercises the gRPC-free generation module: slot
// binding rules, fail-closed gate ordering, greedy argmax determinism,
// per-token emission, EOS/length termination, and client cancellation.
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/generation.h"

using okaki::engine::FinishReason;
using okaki::engine::GenerateParams;
using okaki::engine::GenerationError;
using okaki::engine::GenerationResult;
using okaki::engine::GenerationSlot;
using okaki::engine::greedy_argmax;
using okaki::engine::LogitsProvider;

namespace {

constexpr const char* kPlanId = "plan-0000000000000000000000000000000000000000000000000000000001";
const std::string kDigest = std::string(64, 'a');

// Deterministic provider: token i of the sequence maps to a logits row where
// vocabulary entry (token + step_offset) % vocab wins, so the emitted stream
// is exactly predictable without a real model.
class RampingProvider final : public LogitsProvider {
  public:
    explicit RampingProvider(std::int64_t fail_after_steps = -1)
        : fail_after_steps_(fail_after_steps) {}
    std::uint32_t vocab_size() const noexcept override { return vocab_; }
    std::uint32_t eos_token() const noexcept override { return eos_; }
    bool compute_logits(std::span<const std::uint32_t> tokens,
                        float* logits) noexcept override {
        if (fail_after_steps_ >= 0 &&
            static_cast<std::int64_t>(tokens.size()) >= fail_after_steps_) {
            return false;
        }
        for (std::uint32_t i = 0; i < vocab_; ++i) {
            logits[i] = static_cast<float>(i);
        }
        // Bias toward the requested token so greedy decoding is observable.
        if (!tokens.empty()) {
            const std::uint32_t last = tokens.back();
            if (last < vocab_) {
                logits[last] += 1000.0f;
            }
        }
        return true;
    }

  private:
    std::uint32_t vocab_ = 8;
    std::uint32_t eos_ = 7;
    std::int64_t fail_after_steps_ = -1;
};

GenerationResult run(GenerationSlot& slot, LogitsProvider& provider,
                     std::vector<std::uint32_t>& emitted,
                     const std::vector<std::uint32_t>& prompt = {1, 2},
                     std::int32_t max_new = 4) {
    GenerateParams params;
    params.plan_id = kPlanId;
    params.correlation_id = "corr-1";
    params.prompt_tokens = prompt;
    params.max_new_tokens = max_new;
    return okaki::engine::run_greedy_generation(
        slot, params, provider, [&](std::uint32_t token) {
            emitted.push_back(token);
            return true;
        });
}

}  // namespace

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }

    // --- greedy_argmax: maximum wins, ties resolve to the lowest index.
    {
        const float logits[] = {1.0f, 5.0f, 5.0f, 2.0f};
        assert(greedy_argmax(logits, 4) == 1);
        const float negatives[] = {-3.0f, -7.0f, -3.5f};
        assert(greedy_argmax(negatives, 3) == 0);
    }

    // --- slot binding: canonical digest only, no rebind, unload matches id.
    {
        GenerationSlot slot;
        assert(!slot.loaded());
        assert(!slot.bind(kPlanId, "short"));
        assert(!slot.bind(kPlanId, std::string(64, 'A')));  // uppercase not canonical
        assert(!slot.bind("", kDigest));
        assert(slot.bind(kPlanId, kDigest));
        assert(slot.loaded());
        assert(!slot.bind(kPlanId, kDigest));  // rebind rejected even for same plan
        assert(!slot.unbind("other-plan"));
        assert(slot.unbind(kPlanId));
        assert(!slot.loaded());
    }

    // --- gating: empty slot, wrong plan, invalid request, dead provider.
    {
        GenerationSlot slot;
        RampingProvider provider;
        std::vector<std::uint32_t> emitted;
        GenerationResult result = run(slot, provider, emitted);
        assert(result.error == GenerationError::kNotLoaded);
        assert(emitted.empty());

        slot.bind(kPlanId, kDigest);
        GenerateParams wrong_plan;
        wrong_plan.plan_id = "another-plan";
        const std::vector<std::uint32_t> one_token = {1};
        wrong_plan.prompt_tokens = one_token;
        wrong_plan.max_new_tokens = 1;
        result = okaki::engine::run_greedy_generation(
            slot, wrong_plan, provider,
            [&](std::uint32_t) { return true; });
        assert(result.error == GenerationError::kPlanMismatch);

        // Plan failures keep precedence over request validation: an invalid
        // request on an empty slot or a wrong plan reports the gate failure,
        // not kInvalidRequest (fixed gating order, generation.h).
        {
            GenerationSlot empty;
            GenerateParams bad;  // empty prompt + zero budget
            result = okaki::engine::run_greedy_generation(
                empty, bad, provider,
                [&](std::uint32_t) { return true; });
            assert(result.error == GenerationError::kNotLoaded);
            result = okaki::engine::run_greedy_generation(
                slot, bad, provider,
                [&](std::uint32_t) { return true; });
            assert(result.error == GenerationError::kPlanMismatch);
        }

        const std::vector<std::uint32_t> empty_prompt;
        result = run(slot, provider, emitted, empty_prompt, 2);
        assert(result.error == GenerationError::kInvalidRequest);
        result = run(slot, provider, emitted, {1, 2}, 0);
        assert(result.error == GenerationError::kInvalidRequest);

        // Provider failure after the gate: fail closed, no tokens reported.
        RampingProvider dying(0);  // fails on the first decode step
        result = run(slot, dying, emitted, {1}, 3);
        assert(result.error == GenerationError::kNoExecutor);
        assert(result.tokens.empty());
    }

    // --- happy path: deterministic stream, length termination, slot free
    // afterwards (lease releases even on the failure paths above).
    {
        GenerationSlot slot;
        slot.bind(kPlanId, kDigest);
        RampingProvider provider;
        std::vector<std::uint32_t> emitted;
        GenerationResult result = run(slot, provider, emitted, {3}, 3);
        assert(result.error == GenerationError::kOk);
        assert(result.finish == FinishReason::kLength);
        // Each step boosts the previous token, so the stream echoes the
        // prompt's last token and then keeps winning on it below vocab range.
        assert(!emitted.empty());
        assert(result.tokens == emitted);
        for (const std::uint32_t token : emitted) {
            assert(token < provider.vocab_size());
        }
        // Slot is free again: a second generation on the same plan succeeds.
        std::vector<std::uint32_t> again;
        result = run(slot, provider, again, {4}, 1);
        assert(result.error == GenerationError::kOk);
    }

    // --- EOS terminates with kStop and excludes further tokens.
    {
        GenerationSlot slot;
        slot.bind(kPlanId, kDigest);
        // Provider whose logits always peak at the EOS token.
        struct EosProvider final : LogitsProvider {
            std::uint32_t vocab_size() const noexcept override { return 8; }
            std::uint32_t eos_token() const noexcept override { return 7; }
            bool compute_logits(std::span<const std::uint32_t>,
                                float* logits) noexcept override {
                for (std::uint32_t i = 0; i < 8; ++i) {
                    logits[i] = i == 7 ? 10.0f : 1.0f;
                }
                return true;
            }
        } eos_provider;
        std::vector<std::uint32_t> emitted;
        GenerationResult result = run(slot, eos_provider, emitted, {1}, 5);
        assert(result.error == GenerationError::kOk);
        assert(result.finish == FinishReason::kStop);
        assert(result.tokens.size() == 1 && result.tokens[0] == 7);
    }

    // --- cancellation: emit returning false stops the loop without error and
    // releases the slot (RT-API-007).
    {
        GenerationSlot slot;
        slot.bind(kPlanId, kDigest);
        RampingProvider provider;
        GenerateParams params;
        params.plan_id = kPlanId;
        const std::vector<std::uint32_t> prompt = {1};
        params.prompt_tokens = prompt;
        params.max_new_tokens = 10;
        int seen = 0;
        GenerationResult result = okaki::engine::run_greedy_generation(
            slot, params, provider, [&](std::uint32_t) { return ++seen < 3; });
        assert(result.error == GenerationError::kOk);
        assert(result.cancelled);
        assert(result.tokens.size() == 2);
        // Slot free: unbind succeeds even though generation stopped early.
        assert(slot.unbind(kPlanId));
    }

    // --- busy slot: a nested generation while one lease is held is rejected.
    {
        GenerationSlot slot;
        slot.bind(kPlanId, kDigest);
        RampingProvider provider;
        GenerationError nested_error = GenerationError::kOk;
        {
            const GenerationSlot::Lease lease(slot, kPlanId, nested_error);
            assert(lease.held());
            // Busy slot also blocks unload.
            assert(!slot.unbind(kPlanId));
            std::vector<std::uint32_t> emitted;
            GenerationResult result = run(slot, provider, emitted);
            assert(result.error == GenerationError::kSlotBusy);
        }
        assert(nested_error == GenerationError::kOk);
    }

    std::cout << "generation_test: all assertions passed\n";
    return 0;
}