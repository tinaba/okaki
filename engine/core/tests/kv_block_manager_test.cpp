// Paged KV block manager tests (PR-044, RT-SRV-002): bounded pool, atomic
// reservation, per-slot bound, and the release-time ownership audit.
#include <string>
#include <vector>

// Supplies a live <cassert>: it undefines NDEBUG before including it, which a
// per-test `#undef` cannot do reliably (see #122).
#include "okaki/testing/assert_liveness.h"

#include "okaki/kv_block_manager.h"

using okaki::core::KvBlockManagerConfig;
using okaki::core::KvStatus;
using okaki::core::PagedKvBlockManager;

namespace {

KvBlockManagerConfig make_config(std::size_t total, std::size_t per_slot) {
    KvBlockManagerConfig config;
    config.block_bytes = 1ULL << 20;  // 1 MiB blocks for the assertions below
    config.total_blocks = total;
    config.max_blocks_per_slot = per_slot;
    return config;
}

// Deterministic pseudo-random interleaving (no RNG dependency): exercises
// reserve/grow/release churn and checks the audit invariant every step.
void churn_run() {
    PagedKvBlockManager mgr(make_config(64, 8));
    assert(mgr.audit().consistent);
    std::uint64_t next_slot = 1;
    std::vector<std::uint64_t> live;
    unsigned seed = 12345u;
    for (int step = 0; step < 2000; ++step) {
        seed = seed * 1103515245u + 12345u;
        const unsigned choice = (seed >> 16) % 10u;
        if (choice < 5u || live.empty()) {
            const std::size_t want = (seed >> 8) % 8u + 1u;
            const auto res = mgr.reserve_slot(next_slot, want);
            if (res.status == KvStatus::Ok) {
                live.push_back(next_slot);
            } else {
                // Refusals must change nothing (atomic reservation).
                assert(res.granted == 0);
            }
            ++next_slot;
        } else if (choice < 8u) {
            const std::uint64_t slot = live[(seed >> 4) % live.size()];
            const auto res = mgr.grow_slot(slot, (seed >> 8) % 4u + 1u);
            assert(res.granted == 0 || res.status == KvStatus::Ok);
        } else {
            const std::size_t before = live.size();
            const std::uint64_t slot = live[(seed >> 4) % live.size()];
            const auto res = mgr.release_slot(slot);
            if (res.status == KvStatus::Ok) {
                assert(res.released > 0);
                live.erase(live.begin() + static_cast<long>((seed >> 4) % before));
            } else {
                assert(res.status == KvStatus::OwnershipViolation);
            }
        }
        assert(mgr.audit().consistent);
        assert(mgr.free_blocks() + mgr.owned_blocks() == 64u);
    }
}

}  // namespace

int main() {
    if (const int liveness = okaki::testing::guard_assertions_are_live(); liveness != 0) {
        return liveness;
    }

    // Nominal lifecycle: reserve, grow within the bound, release, re-audit.
    {
        PagedKvBlockManager mgr(make_config(16, 4));
        assert(mgr.free_blocks() == 16);
        auto res = mgr.reserve_slot(7, 3);
        assert(res.status == KvStatus::Ok && res.granted == 3);
        assert(mgr.free_blocks() == 13);
        assert(mgr.blocks_owned(7) == 3);

        auto grown = mgr.grow_slot(7, 1);
        assert(grown.status == KvStatus::Ok && grown.granted == 1);
        assert(mgr.blocks_owned(7) == 4);

        // The per-slot bound blocks further growth.
        auto over = mgr.grow_slot(7, 1);
        assert(over.status == KvStatus::SlotLimitExceeded);
        assert(mgr.blocks_owned(7) == 4 && mgr.free_blocks() == 12);

        auto released = mgr.release_slot(7);
        assert(released.status == KvStatus::Ok && released.released == 4);
        assert(mgr.free_blocks() == 16 && mgr.slot_count() == 0);
        assert(mgr.audit().consistent);
    }

    // Capacity exhaustion is all-or-nothing: a request larger than the free
    // pool changes nothing and reports the overload code.
    {
        PagedKvBlockManager mgr(make_config(10, 10));
        auto first = mgr.reserve_slot(1, 6);
        assert(first.status == KvStatus::Ok);
        auto second = mgr.reserve_slot(2, 5);
        assert(second.status == KvStatus::CapacityExceeded);
        assert(second.error_code == "OKK-SRV-OVERLOADED");
        assert(second.granted == 0);
        assert(mgr.free_blocks() == 4 && mgr.slot_count() == 1);

        // Growth past the per-slot bound is refused atomically, keeping the
        // held blocks (the slot bound is checked before pool capacity).
        auto grow = mgr.grow_slot(1, 5);
        assert(grow.status == KvStatus::SlotLimitExceeded);
        assert(mgr.blocks_owned(1) == 6);

        // Growing within the remaining capacity works.
        auto fit = mgr.grow_slot(1, 4);
        assert(fit.status == KvStatus::Ok);
        assert(mgr.free_blocks() == 0);
        assert(mgr.owned_blocks() == 10);
    }

    // Invalid geometry fails closed at construction and on every call.
    {
        PagedKvBlockManager mgr(make_config(8, 0));  // per-slot bound of 0
        auto res = mgr.reserve_slot(1, 1);
        assert(res.status == KvStatus::InvalidConfig);
        assert(!mgr.audit().consistent);

        PagedKvBlockManager oversized(make_config(4, 5));  // bound > pool
        assert(oversized.reserve_slot(1, 1).status == KvStatus::InvalidConfig);
    }

    // Zero-block requests and unknown-slot operations are rejected.
    {
        PagedKvBlockManager mgr(make_config(8, 4));
        assert(mgr.reserve_slot(1, 0).status == KvStatus::InvalidRequest);
        assert(mgr.grow_slot(1, 1).status == KvStatus::UnknownSlot);
        assert(mgr.release_slot(1).status == KvStatus::UnknownSlot);
        // A live slot must grow, never re-reserve (no aliased ownership).
        assert(mgr.reserve_slot(1, 2).status == KvStatus::Ok);
        assert(mgr.reserve_slot(1, 1).status == KvStatus::InvalidRequest);
    }

    // Release of a slot that never existed is rejected, and a released slot
    // cannot be released twice.
    {
        PagedKvBlockManager mgr(make_config(8, 4));
        assert(mgr.release_slot(42).status == KvStatus::UnknownSlot);
        assert(mgr.reserve_slot(3, 2).status == KvStatus::Ok);
        assert(mgr.release_slot(3).status == KvStatus::Ok);
        assert(mgr.release_slot(3).status == KvStatus::UnknownSlot);
        assert(mgr.free_blocks() == 8);
    }

    // Deterministic interleaved churn keeps the audit invariant holding.
    churn_run();

    return 0;
}