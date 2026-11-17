#pragma once

// The ECS concurrent storage: the handle table that lets any thread reserve and
// release entity slots, while only the owner thread composes entity data.
//
// Behavior contract: docs/design/ecs-concurrent-notes.md (Room A reference
// reading; two-room clean-room split). The invariants this type owns:
//
//   1. a slot is published by exactly one store - visible-and-live or
//      invisible, never half-built (a release store publishes the slot's
//      generation, and the released page count is sequenced after it);
//   2. a generation-carrying handle rejects stale use - a slot only re-enters
//      the free list after its generation advanced;
//   3. free-list and page-table mutation is lock-serialized under one mutex in
//      a fixed order (free list, then page allocation), and publication is
//      atomic - so N threads reserving hand each index out exactly once;
//   8. entity *creation* is serialized outside this type: archetype and chunk
//      structures are manager-wide, so compose happens on the owner thread.
//
// Nothing here touches payload bytes: `EntityManager` owns the archetype/chunk
// storage and the payload layout.

#include "whale/core/Config.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

// ---------------------------------------------------------------------------
// Deterministic lowest-free index reuse (StateStream commit,
// ). This is the ECS/Relay host extension of the earlier
// destruction-only port; the physics DestructionSystem switch is not touched.
// Whale has no partitioned sparse array here: the LIFO
// free list is replaced by "take the lowest free index" when the gate is ON.
// This block is intentionally duplicated verbatim in ConcurrentStore.h and
// Relay.h behind the same guard so the ECS and Relay libraries share ONE
// process-wide switch and one counter set without an include or link
// dependency (whale_relay depends on whale_core only). Keep both copies
// identical. No element layout, wire or save-format change: OFF is the
// original LIFO behavior with untouched counters.
// ---------------------------------------------------------------------------
#ifndef WHALE_SLOT_REUSE_GATE_DEFINED
#define WHALE_SLOT_REUSE_GATE_DEFINED

namespace whale::slot_reuse {

inline constexpr u32 kNoFreeIndex = 0xFFFFFFFFu;

inline std::atomic<bool> g_lowest_free_index_first{false};

inline void set_lowest_free_index_first(bool enabled) noexcept {
    g_lowest_free_index_first.store(enabled, std::memory_order_relaxed);
}

[[nodiscard]] inline bool lowest_free_index_first() noexcept {
    return g_lowest_free_index_first.load(std::memory_order_relaxed);
}

// Process-wide diagnostics. `free_*` is a snapshot of the free structure most
// recently mutated under the gate (each host owns a separate structure).
struct Stats {
    u64 reused_slots = 0;
    u64 mismatches = 0;
    u32 free_count = 0;
    u32 free_lowest = kNoFreeIndex;
    u32 free_highest = kNoFreeIndex;
    u32 free_back = kNoFreeIndex;
};

inline std::atomic<u64> g_reused_slots{0};
inline std::atomic<u64> g_mismatches{0};
inline std::atomic<u32> g_free_count{0};
inline std::atomic<u32> g_free_lowest{kNoFreeIndex};
inline std::atomic<u32> g_free_highest{kNoFreeIndex};
inline std::atomic<u32> g_free_back{kNoFreeIndex};

// Called only while the gate is ON. `taken == kNoFreeIndex` is a fresh append,
// not a reuse; a `taken != lowest_free` mismatch would mean an allocator did
// not hand out the lowest free index.
inline void note_reuse(u32 taken, u32 lowest_free) noexcept {
    if (taken == kNoFreeIndex) {
        return;
    }
    g_reused_slots.fetch_add(1, std::memory_order_relaxed);
    if (taken != lowest_free) {
        g_mismatches.fetch_add(1, std::memory_order_relaxed);
    }
}

inline void note_free_shape(u32 count, u32 lowest, u32 highest, u32 back) noexcept {
    g_free_count.store(count, std::memory_order_relaxed);
    g_free_lowest.store(lowest, std::memory_order_relaxed);
    g_free_highest.store(highest, std::memory_order_relaxed);
    g_free_back.store(back, std::memory_order_relaxed);
}

[[nodiscard]] inline Stats reuse_stats() noexcept {
    return Stats{g_reused_slots.load(std::memory_order_relaxed),
                 g_mismatches.load(std::memory_order_relaxed),
                 g_free_count.load(std::memory_order_relaxed),
                 g_free_lowest.load(std::memory_order_relaxed),
                 g_free_highest.load(std::memory_order_relaxed),
                 g_free_back.load(std::memory_order_relaxed)};
}

inline void reset_reuse_stats() noexcept {
    g_reused_slots.store(0, std::memory_order_relaxed);
    g_mismatches.store(0, std::memory_order_relaxed);
    g_free_count.store(0, std::memory_order_relaxed);
    g_free_lowest.store(kNoFreeIndex, std::memory_order_relaxed);
    g_free_highest.store(kNoFreeIndex, std::memory_order_relaxed);
    g_free_back.store(kNoFreeIndex, std::memory_order_relaxed);
}

} // namespace whale::slot_reuse

#endif // WHALE_SLOT_REUSE_GATE_DEFINED

namespace whale::ecs {

// The "no such slot" answer this store returns. Named apart from
// `kHandleIndexInvalid` so this header needs no ECS header: it is included *from*
// Ecs.h, and a cycle would follow otherwise.
inline constexpr u32 kHandleIndexInvalid = 0xFFFFFFFFu;

// One page of handle slots. A slot's generation is published by a single
// release store; the page itself is published into the page table first.
struct alignas(64) HandlePage {
    std::atomic<std::uint32_t> generations[1024]{};
};

// The slot store. `reserve()` and `release()` are safe from any thread.
class ConcurrentStore {
public:
    ConcurrentStore() = default;

    ConcurrentStore(const ConcurrentStore&) = delete;
    ConcurrentStore& operator=(const ConcurrentStore&) = delete;

    // Slots per published page.
    static constexpr u32 kEntitiesPerPage = 1024;

    // Takes a free slot and publishes it atomically. Any thread. Returns
    // kHandleIndexInvalid only when the store cannot publish another page.
    [[nodiscard]] u32 reserve();

    // Returns a slot to the free list and advances its generation, so a stale
    // handle for it can never resolve again (invariant 2). Any thread.
    void release(u32 index);

    // The generation currently published for a slot; 0 means not live. A
    // caller-gated read: the caller must have established publication through
    // `is_valid_index()` first, exactly like the reference's LookupEntity.
    [[nodiscard]] u32 generation_of(u32 index) const;

    // True when the slot's page is published and the slot is live. This is the
    // publication test the reference exposes through its IsValidIndex.
    [[nodiscard]] bool is_valid_index(u32 index) const;

    // Number of published pages (an acquire load; a bound, not the publication
    // point).
    [[nodiscard]] u32 page_count() const;

    // Slot capacity reachable through the published pages.
    [[nodiscard]] u32 capacity() const;

    // Slots currently handed out (debug/verification counters).
    [[nodiscard]] u32 live_count() const;
    [[nodiscard]] u32 released_count() const;

private:
    // Publishes one page; the caller holds the mutex.
    void add_page_locked();

    // Slot capacity of the published-page table. The table is never reallocated
    // (its address is stable for every reader), so a store serves up to
    // kMaxPages * kEntitiesPerPage handles and then refuses to grow.
    static constexpr u32 kMaxPages = 1024;

    mutable std::mutex store_mutex_;
    // Freed slots with the generation their next reservation must carry. The
    // generation advances on every release, so a stale handle stays dead.
    struct FreeEntry {
        u32 index = kHandleIndexInvalid;
        u32 next_generation = 0;
    };
    std::vector<FreeEntry> free_list_;
    // The published page slots: a page-pointer store publishes the page, and
    // the count store is sequenced after it. Never reallocated, so a reader
    // that loads a slot by index keeps a valid base address. The table is sized
    // once, at construction, for kMaxPages pages.
    std::unique_ptr<std::atomic<HandlePage*>[]> slots_ =
        std::make_unique<std::atomic<HandlePage*>[]>(kMaxPages);
    std::vector<std::unique_ptr<HandlePage>> owned_pages_;
    u32 next_fresh_index_ = 0;
    std::atomic<u32> page_count_{0};
    std::atomic<u32> live_count_{0};
    std::atomic<u32> released_count_{0};
};

} // namespace whale::ecs
