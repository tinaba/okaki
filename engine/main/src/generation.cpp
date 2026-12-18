#include "okaki/generation.h"

#include <utility>

namespace okaki::engine {
namespace {

bool is_canonical_digest(const std::string& digest) noexcept {
    if (digest.size() != 64) {
        return false;
    }
    for (const char c : digest) {
        const bool digit = c >= '0' && c <= '9';
        const bool lower_hex = c >= 'a' && c <= 'f';
        if (!digit && !lower_hex) {
            return false;
        }
    }
    return true;
}

}  // namespace

std::uint32_t greedy_argmax(const float* logits, std::size_t vocab_size) noexcept {
    std::uint32_t best = 0;
    if (logits == nullptr || vocab_size == 0) {
        return best;
    }
    float best_value = logits[0];
    for (std::size_t i = 1; i < vocab_size; ++i) {
        // Strictly-greater comparison keeps ties at the lowest index.
        if (logits[i] > best_value) {
            best_value = logits[i];
            best = static_cast<std::uint32_t>(i);
        }
    }
    return best;
}

bool GenerationSlot::bind(const std::string& plan_id, const std::string& plan_digest) noexcept {
    if (plan_id.empty() || !is_canonical_digest(plan_digest)) {
        return false;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    if (!plan_id_.empty() || occupied_) {
        return false;
    }
    plan_id_ = plan_id;
    plan_digest_ = plan_digest;
    return true;
}

bool GenerationSlot::unbind(const std::string& plan_id) noexcept {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (plan_id_ != plan_id || plan_id_.empty() || occupied_) {
        return false;
    }
    plan_id_.clear();
    plan_digest_.clear();
    return true;
}

bool GenerationSlot::loaded() const noexcept {
    const std::lock_guard<std::mutex> lock(mutex_);
    return !plan_id_.empty();
}

bool GenerationSlot::matches_plan(const std::string& plan_id,
                                  GenerationError& failure) const {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (plan_id_.empty()) {
        failure = GenerationError::kNotLoaded;
        return false;
    }
    if (plan_id_ != plan_id) {
        failure = GenerationError::kPlanMismatch;
        return false;
    }
    return true;
}

void GenerationSlot::release() noexcept {
    const std::lock_guard<std::mutex> lock(mutex_);
    occupied_ = false;
}

GenerationSlot::Lease::Lease(GenerationSlot& slot, const std::string& plan_id,
                             GenerationError& failure) : slot_(&slot) {
    const std::lock_guard<std::mutex> lock(slot.mutex_);
    if (slot.plan_id_.empty()) {
        failure = GenerationError::kNotLoaded;
        return;
    }
    if (slot.plan_id_ != plan_id) {
        failure = GenerationError::kPlanMismatch;
        return;
    }
    if (slot.occupied_) {
        failure = GenerationError::kSlotBusy;
        return;
    }
    slot.occupied_ = true;
    held_ = true;
}

GenerationSlot::Lease::~Lease() {
    if (held_) {
        slot_->release();
    }
}

GenerationSlot::Lease::Lease(Lease&& other) noexcept
    : slot_(other.slot_), held_(other.held_) {
    other.held_ = false;
}

GenerationSlot::Lease& GenerationSlot::Lease::operator=(Lease&& other) noexcept {
    if (this != &other) {
        if (held_) {
            slot_->release();
        }
        slot_ = other.slot_;
        held_ = other.held_;
        other.held_ = false;
    }
    return *this;
}

GenerationResult run_greedy_generation(GenerationSlot& slot, const GenerateParams& params,
                                       LogitsProvider& provider,
                                       const std::function<bool(std::uint32_t)>& emit) {
    GenerationResult result;
    GenerationError failure = GenerationError::kOk;
    // Fixed gating order (generation.h): loaded -> plan match -> valid
    // request -> slot free -> executor available. Plan failures must not be
    // masked by request validation; the lease re-checks every gate
    // atomically, so the advisory pre-check cannot bypass anything.
    if (!slot.matches_plan(params.plan_id, failure)) {
        result.error = failure;
        return result;
    }
    if (params.prompt_tokens.empty() || params.max_new_tokens <= 0) {
        result.error = GenerationError::kInvalidRequest;
        return result;
    }
    const GenerationSlot::Lease lease(slot, params.plan_id, failure);
    if (!lease.held()) {
        result.error = failure;
        return result;
    }

    const std::uint32_t vocab = provider.vocab_size();
    if (vocab == 0) {
        // No executor bound to the slot yet (weights land with a later M5
        // PR): fail closed instead of emitting an empty "successful" stream
        // (RT-COMP-007).
        result.error = GenerationError::kNoExecutor;
        return result;
    }
    const std::uint32_t eos = provider.eos_token();

    std::vector<std::uint32_t> tokens;
    tokens.reserve(params.prompt_tokens.size() + static_cast<std::size_t>(params.max_new_tokens));
    tokens.assign(params.prompt_tokens.begin(), params.prompt_tokens.end());
    std::vector<float> logits(vocab);

    for (std::int32_t step = 0; step < params.max_new_tokens; ++step) {
        if (!provider.compute_logits(tokens, logits.data())) {
            result.error = GenerationError::kNoExecutor;
            result.tokens.clear();
            return result;
        }
        const std::uint32_t next = greedy_argmax(logits.data(), vocab);
        if (!emit(next)) {
            // Client cancelled: close the stream without error (RT-API-007);
            // the lease releases here and the KV budget is reclaimed by the
            // session owner.
            result.cancelled = true;
            return result;
        }
        tokens.push_back(next);
        result.tokens.push_back(next);
        if (next == eos) {
            result.finish = FinishReason::kStop;
            return result;
        }
    }
    result.finish = FinishReason::kLength;
    return result;
}

}  // namespace okaki::engine