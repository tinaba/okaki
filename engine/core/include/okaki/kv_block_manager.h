// Paged KV-cache block manager (design §7.1 `kv`, RT-SRV-002; ownership
// audit §10.3): a bounded pool of fixed-size KV blocks with slot-scoped
// ownership. Reservations are atomic - either the full request is granted or
// nothing changes (§7.1: "atomic or the request stays queued") - and a slot's
// blocks are freed on release only after an ownership audit, so a corrupted
// owner table fails closed with OKK-SRV-KV-OWNERSHIP instead of leaking or
// double-freeing blocks. Vendor-neutral: block ids are plain integers; the
// backend adapter maps them onto device memory.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace okaki::core {

// Admission-sized geometry (design §6.1: kv_bytes = slots x context x
// kv_format, split into fixed-size blocks). Every field is validated at
// construction; a zero or overflowing value fails closed.
struct KvBlockManagerConfig {
    // Bytes one block covers, taken from the admission plan's KV format and
    // block-size decision (RT-ADM-007 input). Must be non-zero.
    std::uint64_t block_bytes = 0;
    // Total blocks in the bounded cache; the pool never grows past this, so
    // KV memory is capped (RT-SRV-002).
    std::size_t total_blocks = 0;
    // Upper bound on blocks a single slot may hold, keeping one long context
    // from monopolising the pool (fairness bound, AC-010 companion).
    std::size_t max_blocks_per_slot = 0;
};

// Outcome of a reservation or release. OwnershipViolation means the audit
// found the owner table inconsistent with the slot's block list; it maps to
// OKK-SRV-KV-OWNERSHIP and the manager then refuses further work.
enum class KvStatus : std::uint8_t {
    Ok,
    InvalidConfig,        // construction-time geometry was not usable
    InvalidRequest,       // zero blocks requested, or per-slot bound zero
    CapacityExceeded,     // pool cannot satisfy the request atomically
    SlotLimitExceeded,    // request would pass the per-slot bound
    UnknownSlot,          // slot id was never reserved (or already released)
    OwnershipViolation,   // ownership audit failed; cache state is not safe
};

struct KvReserveResult {
    KvStatus status = KvStatus::InvalidConfig;
    // Blocks granted (0 unless status == Ok).
    std::size_t granted = 0;
    // Registry code name on failure, empty on success.
    std::string error_code;
};

struct KvReleaseResult {
    KvStatus status = KvStatus::Ok;
    // Blocks returned to the free list (0 unless status == Ok).
    std::size_t released = 0;
    // Registry code name on failure, empty on success.
    std::string error_code;
};

// Whole-pool invariant report (design §10.3 leak/drift regression support,
// NFR-R-005): free + owned must equal total, every owned block must name a
// live slot owner, and every slot block list must agree with the owner table.
struct OwnershipAuditReport {
    bool consistent = false;
    std::size_t free_blocks = 0;
    std::size_t owned_blocks = 0;
    std::size_t slots = 0;
    // Registry code name and one clause of detail when inconsistent.
    std::string error_code;
    std::string detail;
};

class PagedKvBlockManager {
public:
    explicit PagedKvBlockManager(KvBlockManagerConfig config);

    const KvBlockManagerConfig& config() const noexcept { return config_; }
    std::size_t free_blocks() const noexcept { return free_count_; }
    std::size_t owned_blocks() const noexcept { return total_blocks_ - free_count_; }
    std::size_t slot_count() const noexcept { return slot_blocks_.size(); }
    // Blocks currently held by one slot, 0 for an unknown slot.
    std::size_t blocks_owned(std::uint64_t slot_id) const noexcept;

    // Grants exactly `blocks` blocks to `slot_id`, or changes nothing. The
    // slot must be new: a second reservation for a live slot is rejected so
    // two owners can never alias one slot.
    KvReserveResult reserve_slot(std::uint64_t slot_id, std::size_t blocks);

    // Atomically grows a live slot by `additional` blocks; on any refusal the
    // slot keeps exactly the blocks it had.
    KvReserveResult grow_slot(std::uint64_t slot_id, std::size_t additional);

    // Audits ownership, then releases every block of `slot_id` back to the
    // free list. On an audit failure nothing is released and the manager
    // latches shut (subsequent calls fail with OwnershipViolation).
    KvReleaseResult release_slot(std::uint64_t slot_id);

    OwnershipAuditReport audit() const;

private:
    static constexpr std::uint64_t kNoOwner = ~0ULL;

    bool config_usable_() const noexcept;
    // Grants ids from the free list (ascending); caller must have capacity.
    bool take_blocks(std::size_t count, std::uint64_t owner, std::vector<std::size_t>* out);
    void give_blocks(const std::vector<std::size_t>& blocks);

    KvBlockManagerConfig config_;
    std::size_t total_blocks_ = 0;
    std::size_t free_count_ = 0;
    bool latched_ = false;  // fail-closed after an ownership violation
    // Free block ids, ascending at construction. Values are always in
    // [0, total_blocks_) and each id appears at most once.
    std::vector<std::size_t> free_list_;
    // Owner of each block; kNoOwner when free.
    std::vector<std::uint64_t> owner_of_;
    // slot_id -> owned block ids, ascending; map size is the live slot count.
    std::vector<std::pair<std::uint64_t, std::vector<std::size_t>>> slot_blocks_;
};

}  // namespace okaki::core