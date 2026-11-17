#pragma once

#include "whale/core/Config.h"
#include "whale/net/NetTypes.h"

#include <atomic>
#include <map>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

namespace whale::net {



// opt-in subset: generation-safe per-client collect of atomic slot marks.
//
// NOT ported (deliberately): the full the reference mailbox/inbox hierarchy, transaction
// replay, and multi-owner push-model propagation. There is no new wire field,
// no asset/ABI change, and no behaviour at all until a session opts in.
//
// Contract:
// * A slot is (index, generation), keyed by NetId. Marks against an unknown
// slot, a released slot, or a mismatched generation are refused and counted
// as stale; they never reach any subscriber inbox.
// * Field bits are clamped to the 63 low bits of the mark word; bit 63 is the
// slot-dirty flag and can never be supplied by a caller.
// * A mark is an atomic fetch_or, so the slot-dirty flag is re-asserted even
// when the field bits were already present.
// * Every subscriber owns one inbox. A collect reads a subscriber's inbox
// exactly once; a second collect with no new marks yields nothing.

// from inside the visitor is refused, counted, and retained in a deferred
// word that is folded back in when the collect ends, so it is delivered on
// the next collect instead of being lost.
//

// packs
// dirty-object batches into fixed-size storage so a connection's collect does
// not allocate per frame. Whale has no Iris prioritizer buckets or object
// protocols: the per-client inbox CELLS are the analogue, and the u16
// start/count descriptors live in a caller-owned fixed array. A cell aggregates
// all of a slot's field bits into one mark, so a bucket holds at most one mark
// and the two-pass counting sort degenerates to a compact index assignment;
// the start/count contract, original-order fill and zero-count skip are kept.
// All release/guard work stays on the game-thread collect path. This removes
// one heap allocation per client per tick; it is NOT a wire change.
class NetDirtySlots {
public:
    using Bits = u64;

 // Exposed only so callers can supply fixed Cell* storage for collect_into;
 // treat it as opaque and never touch its members directly.
    struct Cell {
        std::atomic<Bits> bits{0};
        std::atomic<Bits> deferred{0};
        std::atomic<u32> generation{0};
        std::atomic<bool> locked{false};
    };

    static constexpr u16 kMaxPackedMarks = 0xFFFFu;

    static constexpr Bits kSlotDirtyBit = Bits{1} << 63;
    static constexpr Bits kFieldBits = kSlotDirtyBit - Bits{1};
    static constexpr u32 kFieldBitCount = 63;

    struct CollectedMark {
        NetId id{};
        Bits bits = 0;
        bool slot_dirty = false;
    };

    NetDirtySlots() = default;
    NetDirtySlots(const NetDirtySlots&) = delete;
    NetDirtySlots& operator=(const NetDirtySlots&) = delete;

 // ---- slot lifecycle ---------------------------------------------------

 // Assigns (or reassigns) a slot index to a generation. Any marks left by a
 // previous generation of the same slot are cleared so they cannot leak into
 // a new entity. Returns false for an invalid NetId.
    [[nodiscard]] bool assign_slot(NetId id) {
        if (!valid_id(id)) {
            return false;
        }
        std::lock_guard<std::mutex> guard(mutex_);
        auto& meta = slots_[id.slot];
        meta.generation = id.generation;
        meta.active = true;
        clear_slot_cells_locked(id.slot);
        return true;
    }

 // Releases a slot. Returns false when the id is stale (unknown slot,
 // already released, or generation mismatch), so a late despawn cannot
 // clear a newer generation's marks.
    [[nodiscard]] bool release_slot(NetId id) {
        if (!valid_id(id)) {
            return false;
        }
        std::lock_guard<std::mutex> guard(mutex_);
        const auto it = slots_.find(id.slot);
        if (it == slots_.end() || !it->second.active || it->second.generation != id.generation) {
            return false;
        }
        it->second.active = false;
        clear_slot_cells_locked(id.slot);
        return true;
    }

 // Used by ReplicationServer::update: if the slot currently holds a different
 // generation it is released (marks cleared) before being re-assigned. Same
 // generation is a no-op that still reports success.
    [[nodiscard]] bool refresh_slot(NetId id) {
        if (!valid_id(id)) {
            return false;
        }
        std::lock_guard<std::mutex> guard(mutex_);
        const auto it = slots_.find(id.slot);
        if (it != slots_.end() && it->second.generation != id.generation) {
            it->second.active = false;
            clear_slot_cells_locked(id.slot);
        }
        auto& meta = slots_[id.slot];
        meta.generation = id.generation;
        meta.active = true;
        return true;
    }

    [[nodiscard]] bool has_slot(NetId id) const {
        if (!valid_id(id)) {
            return false;
        }
        std::lock_guard<std::mutex> guard(mutex_);
        const auto it = slots_.find(id.slot);
        return it != slots_.end() && it->second.active && it->second.generation == id.generation;
    }

 // ---- subscribers ------------------------------------------------------

    void add_subscriber(u32 subscriber) {
        std::lock_guard<std::mutex> guard(mutex_);
        inboxes_.try_emplace(subscriber);
    }

    void remove_subscriber(u32 subscriber) {
        std::lock_guard<std::mutex> guard(mutex_);
        inboxes_.erase(subscriber);
    }

    [[nodiscard]] bool has_subscriber(u32 subscriber) const {
        std::lock_guard<std::mutex> guard(mutex_);
        return inboxes_.contains(subscriber);
    }

    [[nodiscard]] usize subscriber_count() const {
        std::lock_guard<std::mutex> guard(mutex_);
        return inboxes_.size();
    }

 // ---- marks ------------------------------------------------------------

    [[nodiscard]] static constexpr Bits clamp_bits(Bits bits) noexcept { return bits & kFieldBits; }

 // Returns false when the slot is stale or every subscriber inbox refused
 // the mark because it was locked (those marks are deferred, not dropped).
    [[nodiscard]] bool mark(NetId id, Bits bits) {
        const Bits marked = clamp_bits(bits) | kSlotDirtyBit;
        std::lock_guard<std::mutex> guard(mutex_);
        const auto slot_it = slots_.find(id.slot);
        if (!valid_id(id) || slot_it == slots_.end() || !slot_it->second.active ||
            slot_it->second.generation != id.generation) {
            ++stale_rejections_;
            return false;
        }
        bool accepted = false;
        bool had_subscriber = false;
        for (auto& entry : inboxes_) {
            had_subscriber = true;
            auto [cell_it, inserted] = entry.second.cells.try_emplace(id.slot);
            (void)inserted;
            Cell& cell = cell_it->second;
            cell.generation.store(id.generation, std::memory_order_relaxed);
            if (cell.locked.load(std::memory_order_acquire)) {
                ++locked_rejections_;
                cell.deferred.fetch_or(marked, std::memory_order_acq_rel);
            } else {
 // Always set the slot-dirty flag, even when the field bits were
 // already present. fetch_or keeps concurrent marks lossless.
                cell.bits.fetch_or(marked, std::memory_order_acq_rel);
                accepted = true;
            }
        }
        return had_subscriber ? accepted : true;
    }

 // ---- collect ----------------------------------------------------------

 // Visitor receives one CollectedMark per consumed inbox entry. The inbox is
 // locked for the duration of the call: marking it from inside
 // the visitor is refused/counted and delivered on the next collect. The
 // structure mutex is NOT held while visiting, so this is re-entrant safe.
    template <class Visitor>
    usize collect(u32 subscriber, Visitor&& visitor) {
        std::vector<std::pair<u32, Cell*>> snapshot;
        {
            std::lock_guard<std::mutex> guard(mutex_);
            const auto inbox_it = inboxes_.find(subscriber);
            if (inbox_it == inboxes_.end()) {
                return 0u;
            }
            snapshot.reserve(inbox_it->second.cells.size());
            for (auto& entry : inbox_it->second.cells) {
                snapshot.emplace_back(entry.first, &entry.second);
            }
        }

        usize count = 0u;
        for (const auto& item : snapshot) {
            Cell& cell = *item.second;
            cell.locked.store(true, std::memory_order_release);
            const Bits marks = cell.bits.exchange(0, std::memory_order_acq_rel);
            if ((marks & (kSlotDirtyBit | kFieldBits)) != 0u) {
                ++count;
                ++collected_;
                const NetId id(item.first, cell.generation.load(std::memory_order_relaxed));
                visitor(CollectedMark{id, marks & kFieldBits, (marks & kSlotDirtyBit) != 0u});
            }
            cell.locked.store(false, std::memory_order_release);
            const Bits deferred = cell.deferred.exchange(0, std::memory_order_acq_rel);
            if (deferred != 0u) {
                cell.bits.fetch_or(deferred, std::memory_order_acq_rel);
            }
        }
        return count;
    }

    [[nodiscard]] std::vector<CollectedMark> collect(u32 subscriber) {
        std::vector<CollectedMark> marks;
        collect(subscriber, [&marks](const CollectedMark& mark) { marks.push_back(mark); });
        return marks;
    }

 // ---- opt-in packed collect -------------------------

 // Separate process-wide switch, default OFF. It never changes legacy
 // collect() behaviour; the live host checks it before choosing a path.
    static void set_packed_collect_enabled(bool enabled) noexcept {
        packed_enabled_.store(enabled, std::memory_order_relaxed);
    }
    [[nodiscard]] static bool packed_collect_enabled() noexcept {
        return packed_enabled_.load(std::memory_order_relaxed);
    }

 // One descriptor per inbox cell (one slot). "protocol" caches the single
 // slot-liveness lookup made in the count pass; cells with no live slot are
 // counted but skipped by the fill pass and by the visitor.
    struct PackedBucket {
        u16 start = 0;
        u16 count = 0;
        bool protocol = false;
    };

 // Every span is caller-owned; collect_into itself never allocates. cells
 // and buckets need capacity >= the subscriber's cell count, marks needs
 // capacity >= the number of marks to be packed.
    struct PackedBatch {
        std::span<CollectedMark> marks{};
        std::span<Cell*> cells{};
        std::span<PackedBucket> buckets{};
        usize entries = 0; // inbox cells enumerated by the count pass
        usize buckets_visited = 0;
        usize marks_delivered = 0;
        bool order_preserved = false;
        bool overflowed = false;
    };

 // The visitor is called once per non-empty bucket with a slice into
 // batch.marks; zero-count buckets are skipped. On overflow no bits are
 // consumed and no storage is written out of bounds: the legacy collect()
 // path runs instead so every mark is still delivered.
    template <class Visitor>
    usize collect_into(u32 subscriber, PackedBatch& batch, Visitor&& visitor) {
        batch.entries = 0u;
        batch.buckets_visited = 0u;
        batch.marks_delivered = 0u;
        batch.order_preserved = false;
        batch.overflowed = false;
        const usize capacity = batch.marks.size();
        const usize bucket_capacity = batch.buckets.size();
        usize entries = 0u;
        bool overflow = false;
        {
            std::lock_guard<std::mutex> guard(mutex_);
            auto inbox_it = inboxes_.find(subscriber);
            if (inbox_it == inboxes_.end()) {
                return 0u;
            }
            auto& cells = inbox_it->second.cells;
            if (cells.size() > bucket_capacity || bucket_capacity == 0u) {
                overflow = true;
            }
            if (!overflow) {
                for (PackedBucket& desc : batch.buckets) {
                    desc = PackedBucket{};
                }
 // COUNT pass: enumerate every inbox entry, including cells
 // whose slot has no live protocol (counted, then skipped).
                for (auto& entry : cells) {
                    PackedBucket& desc = batch.buckets[entries];
                    Cell& cell = entry.second;
                    desc.protocol =
                        slot_live_locked(entry.first, cell.generation.load(std::memory_order_relaxed));
                    if ((cell.bits.load(std::memory_order_relaxed) & (kSlotDirtyBit | kFieldBits)) != 0u) {
                        desc.count = 1;
                    }
                    ++entries;
                }
 // Assign non-overlapping cumulative u16 starts, then reset
 // counts so the fill pass can write at start + count.
                u32 running = 0u;
                for (usize i = 0u; i < entries; ++i) {
                    PackedBucket& desc = batch.buckets[i];
                    desc.start = static_cast<u16>(running);
                    running += desc.count;
                    desc.count = 0;
                    if (running > capacity || running > static_cast<u32>(kMaxPackedMarks)) {
                        overflow = true;
                        break;
                    }
                }
                batch.entries = entries;
                packed_entries_counted_.fetch_add(static_cast<u64>(entries), std::memory_order_relaxed);
            }
            if (!overflow) {
 // FILL pass in the same map order, so packed order equals the
 // legacy collect() order. Cells stay locked until after the
 // visitor runs, keeping re-entrant marks deferred.
                usize index = 0u;
                for (auto& entry : cells) {
                    PackedBucket& desc = batch.buckets[index];
                    Cell& cell = entry.second;
                    batch.cells[index] = &cell;
                    cell.locked.store(true, std::memory_order_release);
                    const Bits marks = cell.bits.exchange(0, std::memory_order_acq_rel);
                    if (desc.protocol && (marks & (kSlotDirtyBit | kFieldBits)) != 0u) {
                        const usize offset = static_cast<usize>(desc.start) + desc.count;
                        batch.marks[offset] = CollectedMark{
                            NetId(entry.first, cell.generation.load(std::memory_order_relaxed)),
                            marks & kFieldBits, (marks & kSlotDirtyBit) != 0u};
                        ++desc.count;
                        ++collected_;
                    }
                    ++index;
                }
            }
        }
        if (overflow) {
            batch.overflowed = true;
            packed_overflow_refusals_.fetch_add(1u, std::memory_order_relaxed);
 // The legacy visitor contract is one mark at a time, so adapt it
 // to the packed span-of-one contract before falling back.
            return collect(subscriber, [&visitor](const CollectedMark& mark) {
                visitor(std::span<const CollectedMark>(&mark, 1u));
            });
        }

        for (usize i = 0u; i < entries; ++i) {
            const PackedBucket& desc = batch.buckets[i];
            if (desc.count == 0u) {
                continue;
            }
            visitor(std::span<const CollectedMark>(batch.marks.data() + desc.start, desc.count));
            ++batch.buckets_visited;
            batch.marks_delivered += desc.count;
        }
        batch.order_preserved = true;

        {
            std::lock_guard<std::mutex> guard(mutex_);
            for (usize i = 0u; i < entries; ++i) {
                Cell& cell = *batch.cells[i];
                cell.locked.store(false, std::memory_order_release);
                const Bits deferred = cell.deferred.exchange(0, std::memory_order_acq_rel);
                if (deferred != 0u) {
                    cell.bits.fetch_or(deferred, std::memory_order_acq_rel);
                }
            }
        }

 // One avoided std::vector snapshot allocation per successful non-empty
 // collect (an empty legacy snapshot does not reserve anything).
        if (entries != 0u) {
            packed_allocations_avoided_.fetch_add(1u, std::memory_order_relaxed);
        }
        packed_order_preserved_.fetch_add(1u, std::memory_order_relaxed);
        packed_buckets_visited_.fetch_add(static_cast<u64>(batch.buckets_visited), std::memory_order_relaxed);
        packed_marks_delivered_.fetch_add(static_cast<u64>(batch.marks_delivered), std::memory_order_relaxed);
        return batch.marks_delivered;
    }

 // Diagnostic only: the packed path itself never calls new/malloc. Overflow
 // refusals take the legacy allocating path and are counted separately.
    [[nodiscard]] static constexpr u64 packed_heap_allocations() noexcept { return 0u; }
    [[nodiscard]] static u64 packed_allocations_avoided() noexcept {
        return packed_allocations_avoided_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] static u64 packed_overflow_refusals() noexcept {
        return packed_overflow_refusals_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] static u64 packed_order_preserved_collects() noexcept {
        return packed_order_preserved_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] static u64 packed_buckets_visited() noexcept {
        return packed_buckets_visited_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] static u64 packed_marks_delivered() noexcept {
        return packed_marks_delivered_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] static u64 packed_entries_counted() noexcept {
        return packed_entries_counted_.load(std::memory_order_relaxed);
    }
 // Clears diagnostic counters but leaves the process-wide switch as-is.
    static void reset_packed_collect_counters() noexcept {
        packed_allocations_avoided_.store(0u, std::memory_order_relaxed);
        packed_overflow_refusals_.store(0u, std::memory_order_relaxed);
        packed_order_preserved_.store(0u, std::memory_order_relaxed);
        packed_buckets_visited_.store(0u, std::memory_order_relaxed);
        packed_marks_delivered_.store(0u, std::memory_order_relaxed);
        packed_entries_counted_.store(0u, std::memory_order_relaxed);
    }

 // ---- diagnostics ------------------------------------------------------

    [[nodiscard]] u64 stale_mark_rejections() const noexcept {
        return stale_rejections_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] u64 locked_mark_rejections() const noexcept {
        return locked_rejections_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] u64 collected_marks() const noexcept { return collected_.load(std::memory_order_relaxed); }
 // Reserved for marks with no recovery path. Stale marks have their own
 // counter and locked marks are deferred, so normal operation never adds here.
    [[nodiscard]] u64 lost_marks() const noexcept { return lost_marks_.load(std::memory_order_relaxed); }

private:
    struct SlotMeta {
        u32 generation = 0;
        bool active = false;
    };

    struct Inbox {
        std::map<u32, Cell> cells;
    };

    [[nodiscard]] static constexpr bool valid_id(NetId id) noexcept {
        return id.slot != 0u && id.slot <= kNetIdSlotMask && id.generation != 0u &&
               id.generation <= kNetIdGenerationMask;
    }

 // mutex_ must be held. This is the Whale analogue of an Iris object's
 // protocol lookup: a cell whose slot was released or reused has none.
    [[nodiscard]] bool slot_live_locked(u32 slot, u32 generation) const noexcept {
        const auto it = slots_.find(slot);
        return it != slots_.end() && it->second.active && it->second.generation == generation;
    }

 // mutex_ must be held. Cell nodes are never erased from an inbox, so a Cell*
 // captured for a collect stays valid while the visitor runs.
    void clear_slot_cells_locked(u32 slot) {
        for (auto& entry : inboxes_) {
            const auto it = entry.second.cells.find(slot);
            if (it != entry.second.cells.end()) {
                it->second.bits.store(0, std::memory_order_relaxed);
                it->second.deferred.store(0, std::memory_order_relaxed);
                it->second.generation.store(0, std::memory_order_relaxed);
            }
        }
    }

    mutable std::mutex mutex_;
    std::map<u32, SlotMeta> slots_;
    std::map<u32, Inbox> inboxes_;
    std::atomic<u64> stale_rejections_{0};
    std::atomic<u64> locked_rejections_{0};
    std::atomic<u64> collected_{0};
    std::atomic<u64> lost_marks_{0};

 // Process-wide packed-path state; inline so every translation unit shares
 // one switch and one set of diagnostics.
    inline static std::atomic<bool> packed_enabled_{false};
    inline static std::atomic<u64> packed_allocations_avoided_{0};
    inline static std::atomic<u64> packed_overflow_refusals_{0};
    inline static std::atomic<u64> packed_order_preserved_{0};
    inline static std::atomic<u64> packed_buckets_visited_{0};
    inline static std::atomic<u64> packed_marks_delivered_{0};
    inline static std::atomic<u64> packed_entries_counted_{0};
};

} // namespace whale::net
