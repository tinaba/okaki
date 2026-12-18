// Single-slot generation state and greedy sampling (PR-041, RT-SRV-001
// partial / RT-COMP-007, design §5.3 + Appendix A). This module is gRPC-free
// so the gating and streaming semantics are unit-testable in isolation; the
// thin service wrapper maps GenerationError onto stable gRPC statuses.
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace okaki::engine {

// Fail-closed outcomes of one generation request. Each maps to exactly one
// stable gRPC status in the service wrapper; no outcome may ever be reported
// as a successful stream unless generation actually completed (RT-COMP-007).
enum class GenerationError : std::uint8_t {
    kOk = 0,
    // No plan is bound to the single slot: the engine is not serving.
    kNotLoaded,
    // The request's plan_id does not match the bound plan (stale plan).
    kPlanMismatch,
    // Another generation owns the single slot right now.
    kSlotBusy,
    // The slot is loaded but no weights/executor are bound yet; model
    // provisioning lands with a later M5 PR (fail closed, never a silent
    // empty stream).
    kNoExecutor,
    // The request itself is invalid (empty prompt, non-positive budget).
    kInvalidRequest,
};

enum class FinishReason : std::uint8_t {
    kStop = 0,  // EOS generated
    kLength,    // max_new_tokens budget exhausted
};

// Greedy selection over one logits vector: index of the maximum, lowest
// index wins ties (deterministic across backends).
std::uint32_t greedy_argmax(const float* logits, std::size_t vocab_size) noexcept;

// One decode-step source. A production implementation runs the model forward
// pass; tests use a deterministic stub. `compute_logits` fills `logits`
// (vocab_size floats) with the scores for the next token given all tokens so
// far and returns false on any failure — the caller then fails closed.
class LogitsProvider {
  public:
    virtual ~LogitsProvider() = default;
    virtual std::uint32_t vocab_size() const noexcept = 0;
    virtual std::uint32_t eos_token() const noexcept = 0;
    virtual bool compute_logits(std::span<const std::uint32_t> tokens,
                                float* logits) noexcept = 0;
};

struct GenerateParams {
    std::string plan_id;
    std::string correlation_id;
    std::span<const std::uint32_t> prompt_tokens;
    std::int32_t max_new_tokens = 0;
};

struct GenerationResult {
    GenerationError error = GenerationError::kOk;
    // Tokens actually generated (empty unless kOk; truncated on cancellation).
    std::vector<std::uint32_t> tokens;
    FinishReason finish = FinishReason::kLength;
    // True when `emit` returned false (client cancelled, RT-API-007): the
    // stream closes without an error but generation stopped early.
    bool cancelled = false;
};

// The single generation slot: at most one bound plan and at most one active
// generation at a time (design §5.3, one active model instance invariant).
class GenerationSlot {
  public:
    // Binds a plan to an empty slot. The digest must be exactly 64 lowercase
    // hex characters (the canonical plan-digest rendering); binding fails
    // closed otherwise. Re-binding while a plan is loaded is rejected even
    // for the same plan_id: unloading first is explicit.
    bool bind(const std::string& plan_id, const std::string& plan_digest) noexcept;

    // Unbinds the slot; fails when the plan_id does not match or the slot is
    // empty. Unbinding while a generation is active is rejected.
    bool unbind(const std::string& plan_id) noexcept;

    bool loaded() const noexcept;

    // Checks the loaded/plan-match gates without taking the occupancy flag,
    // so request validation can sit between them and the slot-free gate in
    // the fixed gating order below. Advisory only: `Lease` re-checks every
    // gate atomically at acquisition, so a concurrent state change can never
    // bypass a gate. On failure `failure` reports kNotLoaded or kPlanMismatch.
    bool matches_plan(const std::string& plan_id, GenerationError& failure) const;

    // Atomically checks the gating preconditions and takes the occupancy
    // flag in one critical section. On failure `failure` reports which gate
    // rejected the request (kNotLoaded / kPlanMismatch / kSlotBusy) and no
    // lease is held.
    class Lease {
      public:
        Lease(GenerationSlot& slot, const std::string& plan_id, GenerationError& failure);
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        Lease(Lease&& other) noexcept;
        Lease& operator=(Lease&& other) noexcept;
        ~Lease();
        bool held() const noexcept { return held_; }

      private:
        GenerationSlot* slot_;
        bool held_ = false;
    };

  private:
    void release() noexcept;

    mutable std::mutex mutex_;
    std::string plan_id_;
    std::string plan_digest_;
    bool occupied_ = false;
};

// Runs one greedy generation on the slot and emits each sampled token via
// `emit` (return false to cancel, RT-API-007). Gating order is fixed:
// loaded → plan match → valid request → slot free → executor available.
GenerationResult run_greedy_generation(GenerationSlot& slot, const GenerateParams& params,
                                       LogitsProvider& provider,
                                       const std::function<bool(std::uint32_t)>& emit);

}  // namespace okaki::engine