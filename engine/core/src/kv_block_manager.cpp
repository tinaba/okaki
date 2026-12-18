#include "okaki/kv_block_manager.h"

#include <algorithm>
#include <utility>

namespace okaki::core {
namespace {

constexpr const char* kOwnershipCode = "OKK-SRV-KV-OWNERSHIP";
constexpr const char* kCapacityCode = "OKK-SRV-OVERLOADED";

}  // namespace

PagedKvBlockManager::PagedKvBlockManager(KvBlockManagerConfig config) : config_(config) {
    // Fail closed on unusable geometry: allocate nothing, so a hostile or
    // buggy config can never drive a huge allocation before validation.
    if (!config_usable_()) {
        return;
    }
    total_blocks_ = config_.total_blocks;
    free_count_ = total_blocks_;
    owner_of_.assign(total_blocks_, kNoOwner);
    free_list_.reserve(total_blocks_);
    for (std::size_t i = 0; i < total_blocks_; ++i) {
        free_list_.push_back(i);
    }
}

bool PagedKvBlockManager::config_usable_() const noexcept {
    return config_.block_bytes != 0 && config_.total_blocks != 0 &&
           config_.max_blocks_per_slot != 0 &&
           config_.max_blocks_per_slot <= config_.total_blocks;
}

std::size_t PagedKvBlockManager::blocks_owned(std::uint64_t slot_id) const noexcept {
    for (const auto& [id, blocks] : slot_blocks_) {
        if (id == slot_id) {
            return blocks.size();
        }
    }
    return 0;
}

bool PagedKvBlockManager::take_blocks(std::size_t count, std::uint64_t owner,
                                      std::vector<std::size_t>* out) {
    if (count > free_count_) {
        return false;
    }
    out->reserve(out->size() + count);
    for (std::size_t n = 0; n < count; ++n) {
        const std::size_t block = free_list_.back();
        free_list_.pop_back();
        owner_of_[block] = owner;
        out->push_back(block);
    }
    free_count_ -= count;
    return true;
}

void PagedKvBlockManager::give_blocks(const std::vector<std::size_t>& blocks) {
    for (const std::size_t block : blocks) {
        owner_of_[block] = kNoOwner;
        free_list_.push_back(block);
    }
    free_count_ += blocks.size();
}

KvReserveResult PagedKvBlockManager::reserve_slot(std::uint64_t slot_id, std::size_t blocks) {
    KvReserveResult result;
    if (latched_) {
        result.status = KvStatus::OwnershipViolation;
        result.error_code = kOwnershipCode;
        return result;
    }
    if (!config_usable_()) {
        result.status = KvStatus::InvalidConfig;
        return result;
    }
    if (blocks == 0) {
        result.status = KvStatus::InvalidRequest;
        return result;
    }
    if (blocks > config_.max_blocks_per_slot) {
        result.status = KvStatus::SlotLimitExceeded;
        return result;
    }
    for (const auto& [id, owned] : slot_blocks_) {
        if (id == slot_id) {
            // A live slot must grow, never re-reserve: two reservations for
            // one id would alias ownership.
            result.status = KvStatus::InvalidRequest;
            return result;
        }
    }
    if (blocks > free_count_) {
        result.status = KvStatus::CapacityExceeded;
        result.error_code = kCapacityCode;
        return result;
    }
    std::vector<std::size_t> granted;
    if (!take_blocks(blocks, slot_id, &granted)) {
        result.status = KvStatus::CapacityExceeded;
        result.error_code = kCapacityCode;
        return result;
    }
    slot_blocks_.emplace_back(slot_id, std::move(granted));
    result.status = KvStatus::Ok;
    result.granted = blocks;
    return result;
}

KvReserveResult PagedKvBlockManager::grow_slot(std::uint64_t slot_id, std::size_t additional) {
    KvReserveResult result;
    if (latched_) {
        result.status = KvStatus::OwnershipViolation;
        result.error_code = kOwnershipCode;
        return result;
    }
    if (!config_usable_()) {
        result.status = KvStatus::InvalidConfig;
        return result;
    }
    if (additional == 0) {
        result.status = KvStatus::InvalidRequest;
        return result;
    }
    auto slot = std::find_if(slot_blocks_.begin(), slot_blocks_.end(),
                             [slot_id](const auto& entry) { return entry.first == slot_id; });
    if (slot == slot_blocks_.end()) {
        result.status = KvStatus::UnknownSlot;
        return result;
    }
    const std::size_t held = slot->second.size();
    if (additional > config_.max_blocks_per_slot - held) {
        result.status = KvStatus::SlotLimitExceeded;
        return result;
    }
    if (additional > free_count_) {
        result.status = KvStatus::CapacityExceeded;
        result.error_code = kCapacityCode;
        return result;
    }
    std::vector<std::size_t> granted;
    if (!take_blocks(additional, slot_id, &granted)) {
        // take_blocks is all-or-nothing, so a partial grant never happens.
        result.status = KvStatus::CapacityExceeded;
        result.error_code = kCapacityCode;
        return result;
    }
    slot->second.insert(slot->second.end(), granted.begin(), granted.end());
    result.status = KvStatus::Ok;
    result.granted = additional;
    return result;
}

KvReleaseResult PagedKvBlockManager::release_slot(std::uint64_t slot_id) {
    KvReleaseResult result;
    if (latched_) {
        result.status = KvStatus::OwnershipViolation;
        result.error_code = kOwnershipCode;
        return result;
    }
    auto slot = std::find_if(slot_blocks_.begin(), slot_blocks_.end(),
                             [slot_id](const auto& entry) { return entry.first == slot_id; });
    if (slot == slot_blocks_.end()) {
        result.status = KvStatus::UnknownSlot;
        return result;
    }
    // Ownership audit before any release (§10.3): every block the slot lists
    // must still name the slot as owner. A mismatch means the owner table was
    // corrupted; fail closed without touching the pool.
    for (const std::size_t block : slot->second) {
        if (block >= total_blocks_ || owner_of_[block] != slot_id) {
            latched_ = true;
            result.status = KvStatus::OwnershipViolation;
            result.error_code = kOwnershipCode;
            return result;
        }
    }
    give_blocks(slot->second);
    result.released = slot->second.size();
    slot_blocks_.erase(slot);
    result.status = KvStatus::Ok;
    return result;
}

OwnershipAuditReport PagedKvBlockManager::audit() const {
    OwnershipAuditReport report;
    report.free_blocks = free_count_;
    report.owned_blocks = total_blocks_ - free_count_;
    report.slots = slot_blocks_.size();
    if (!config_usable_()) {
        report.error_code = kOwnershipCode;
        report.detail = "manager geometry is invalid; the pool was never built";
        return report;
    }
    if (free_count_ > total_blocks_) {
        report.error_code = kOwnershipCode;
        report.detail = "free block count exceeds pool size";
        return report;
    }
    std::size_t free_seen = 0;
    for (const std::size_t block : free_list_) {
        if (block >= total_blocks_ || owner_of_[block] != kNoOwner) {
            report.error_code = kOwnershipCode;
            report.detail = "free-list entry is not ownerless";
            return report;
        }
        ++free_seen;
    }
    if (free_seen != free_count_) {
        report.error_code = kOwnershipCode;
        report.detail = "free-list length disagrees with the free count";
        return report;
    }
    std::size_t owned_seen = 0;
    for (const auto& [id, blocks] : slot_blocks_) {
        for (const std::size_t block : blocks) {
            if (block >= total_blocks_ || owner_of_[block] != id) {
                report.error_code = kOwnershipCode;
                report.detail = "slot block list disagrees with the owner table";
                return report;
            }
            ++owned_seen;
        }
    }
    if (owned_seen + free_seen != total_blocks_) {
        report.error_code = kOwnershipCode;
        report.detail = "owned and free blocks do not cover the pool";
        return report;
    }
    report.consistent = true;
    return report;
}

}  // namespace okaki::core