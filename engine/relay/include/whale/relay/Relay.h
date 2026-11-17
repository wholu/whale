#pragma once

// Relay: deferred producer -> consumer state handoff.
//
// A producer writes component data into a lane's open tick and closes it; the
// closed tick is an immutable snapshot handed to consumers. Consumers pin one
// tick per lane (the interpolation target waits for the slowest lane read),
// walk Valid / Dirty / Created / Deleted windows, and retire ticks only below
// the oldest tick any live consumer still retains. Handles are move-only and
// refcount their stream so entity data outlives the manager.
//
// Behavior contract is specified in docs/design/relay-notes.md, the two-room
// reference reading this implementation was built from. Single-threaded by
// contract: writes happen inside a producer tick, reads on closed ticks, and
// no internal locking exists.

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/core/Log.h"

#include <atomic>
#include <cstring>
#include <memory>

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

namespace whale::relay {

using TickTime = f64;
using TickIndex = u32;
using StreamId = u64;
// Component type ids are minted by the caller and are opaque to the relay.
using TypeId = u32;

inline constexpr u32 kInvalidLane = 0xFFFFFFFFu;
inline constexpr StreamId kInvalidStream = 0;
inline constexpr TickIndex kInvalidTick = 0xFFFFFFFFu;
inline constexpr u32 kInvalidSlot = 0xFFFFFFFFu;

// Presized, never-reallocating tables are what make stream identity stable, so
// they are hard caps rather than growable capacities.
inline constexpr u32 kMaxLanes = 64;
inline constexpr u32 kMaxStreamsPerLane = 1024;
inline constexpr u32 kMaxConsumersPerLane = 64;
// Retained ticks at which a lane stops closing and fuses into the open tick.
inline constexpr u32 kMaxRetainedTicks = 256;
inline constexpr u32 kMaxComponentBytes = 256;

// One closed snapshot. The time is the producer close time (the value
// interpolation targets); the index is monotonic within the stream.
struct Tick {
    TickTime time = 0.0;
    TickIndex index = kInvalidTick;

    [[nodiscard]] bool is_valid() const { return index != kInvalidTick; }
};

// Entity presence window a consumer visits.
enum class EntityWindow : u8 {
    Valid = 0,  // present in both the previous and current pinned tick
    Dirty,      // a component was written in the current pinned tick
    Created,    // created in the current pinned tick (one-shot per window)
    Deleted,    // released in the current pinned tick (one-shot per window)
};

// One component write recorded inside a tick.
struct ComponentDelta {
    TypeId type = 0;
    u32 slot = kInvalidSlot;
    u32 generation = 0;
    u32 version = 0; // the slot version after this write
    Array<u8> payload;
};

// One closed tick of one stream: the snapshot plus the deltas written in it.
struct ClosedTick {
    Tick tick{};
    Array<ComponentDelta> deltas;
};

class Stream;
struct StreamShared;

// A move-only owning handle for one entity of one stream. The refcount keeps
// the stream's records alive past the manager, which is what lets release
// work at teardown and for handles from another world's stream.
class EntityHandle {
public:
    EntityHandle() = default;
    EntityHandle(EntityHandle&& other) noexcept;
    EntityHandle& operator=(EntityHandle&& other) noexcept;
    EntityHandle(const EntityHandle&) = delete;
    EntityHandle& operator=(const EntityHandle&) = delete;
    ~EntityHandle();

    // Producer-independent: releasing works with no producer and after
    // teardown, exactly as the reference contract requires.
    void release();
    [[nodiscard]] bool is_valid() const;
    [[nodiscard]] u32 slot() const { return slot_; }
    [[nodiscard]] u32 generation() const { return generation_; }

private:
    friend class Stream;
    EntityHandle(std::shared_ptr<StreamShared> stream, u32 slot, u32 generation);

    std::shared_ptr<StreamShared> stream_;
    u32 slot_ = kInvalidSlot;
    u32 generation_ = 0;
};

// A named state channel on a lane: the producer writes into the lane's open
// tick; consumers read the stream's closed ticks. A Stream is a view over the
// lane-owned shared state and is valid while the lane lives.
class Stream {
public:
    Stream() = default;
    Stream(StreamId id, StreamShared* shared);

    [[nodiscard]] StreamId id() const { return id_; }
    // True while the owning lane is alive and the stream exists on it.
    [[nodiscard]] bool is_valid() const { return shared_ != nullptr; }

    // Producer side. All return false (and log) outside an open tick, for a
    // stale handle, or over the per-tick write budget.
    [[nodiscard]] EntityHandle create_entity();
    bool release_entity(EntityHandle handle);
    bool set_component(const EntityHandle& handle, TypeId type, const void* data, u32 bytes);

    // Consumer side.
    [[nodiscard]] const ClosedTick* tick_at(TickIndex index) const;
    [[nodiscard]] TickIndex oldest_retained() const;
    [[nodiscard]] TickIndex newest_retained() const;
    [[nodiscard]] u32 retained_count() const;

    // The newest component value for one entity at or below `index`. Returns
    // false when there is no such write inside the retained window.
    [[nodiscard]] bool component_at(TickIndex index, u32 slot, u32 generation, TypeId type,
                                    const u8*& data, u32& bytes) const;

    // Entity bookkeeping at a tick index.
    [[nodiscard]] u32 entity_capacity() const;
    [[nodiscard]] u32 entity_generation_at(u32 slot) const;
    [[nodiscard]] bool entity_present_at(TickIndex index, u32 slot, u32 generation) const;
    [[nodiscard]] bool entity_created_at(TickIndex index, u32 slot, u32 generation) const;
    [[nodiscard]] bool entity_released_at(TickIndex index, u32 slot, u32 generation) const;
    [[nodiscard]] u32 entity_version_at(TickIndex index, u32 slot, u32 generation) const;

    // Consumer-driven reclaim floor. A stream with no live consumer pins the
    // floor at zero and never reclaims.
    void set_retained_floor(TickIndex floor);
    [[nodiscard]] StreamShared* shared() const { return shared_; }

private:
    StreamId id_ = kInvalidStream;
    StreamShared* shared_ = nullptr;
};

// One producer lane: owns its streams (shared, so handles can refcount them),
// the open tick accumulator, and the consumer floors.
class Lane {
public:
    Lane() = default;
    Lane(u32 lane_id, struct LaneState* state);

    [[nodiscard]] u32 id() const { return lane_id_; }
    [[nodiscard]] bool is_valid() const { return state_ != nullptr; }

    // Streams are created lazily on first use (the consumer side), which is
    // what keeps an unread stream unproduced.
    [[nodiscard]] Stream stream(StreamId stream_id);
    [[nodiscard]] Stream find_stream(StreamId stream_id) const;
    [[nodiscard]] u32 stream_count() const;

    void begin_tick();
    // Closes the open tick into every stream's ring. Past the retained cap the
    // close fuses into the open tick instead (one warning per lane); `force`
    // closes even then and is the teardown path.
    bool end_tick(TickTime time, bool force = false);
    [[nodiscard]] bool is_open() const;
    [[nodiscard]] TickIndex open_index() const;
    // True once the lane has fused a close because it hit the retained cap.
    [[nodiscard]] bool fused() const;

    // Consumer registration (single-threaded). Returns kInvalidLane on
    // overflow. A floor of 0 means "I have collected nothing": nothing is
    // reclaimed below this consumer.
    u32 add_consumer(TickIndex floor = 0);
    bool remove_consumer(u32 consumer_id);
    bool set_consumer_floor(u32 consumer_id, TickIndex floor);
    [[nodiscard]] TickIndex oldest_consumer_floor() const;
    [[nodiscard]] u32 consumer_count() const;

private:
    // Frees ticks below the consumer floor, which is the only reclaim path.
    void retire_below(TickIndex floor);

    u32 lane_id_ = kInvalidLane;
    LaneState* state_ = nullptr;
};

// Owns the presized lane table. The table never reallocates, so lane and
// stream identities stay valid for the manager's lifetime.
class RelayManager {
public:
    RelayManager();
    ~RelayManager();
    RelayManager(RelayManager&&) noexcept;
    RelayManager& operator=(RelayManager&&) noexcept;
    RelayManager(const RelayManager&) = delete;
    RelayManager& operator=(const RelayManager&) = delete;

    [[nodiscard]] Lane lane(u32 lane_id);
    [[nodiscard]] u32 lane_count() const;

    // Lazy stream creation is consumer-side. subscribe creates the stream so
    // the producer's next tick produces it; reserve creates it and stamps an
    // (empty) tick at the next close even with no writes.
    [[nodiscard]] Stream subscribe(u32 lane_id, StreamId stream_id);
    [[nodiscard]] Stream reserve(u32 lane_id, StreamId stream_id);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// A single consumer's frame across lanes: subscribes, pins the oldest
// delivered tick across its lanes (the interpolation target), and advances its
// floors on end so retired ticks can be reclaimed.
class ConsumerFrame {
public:
    explicit ConsumerFrame(RelayManager& manager) : manager_(manager) {}

    void subscribe(u32 lane_id, StreamId stream_id);
    void reserve(u32 lane_id, StreamId stream_id);
    void unsubscribe(u32 lane_id, StreamId stream_id);

    void begin_frame();
    void end_frame();

    // The pinned (oldest delivered) tick per subscribed lane.
    [[nodiscard]] Tick pinned_tick(u32 lane_id) const;
    // The slowest lane across all subscriptions: the interpolation target.
    [[nodiscard]] Tick target() const;

    // Visit every entity in `window` for one stream at its pinned tick. The
    // visitor receives (slot, generation, version, tick_index).
    template <typename Visitor>
    void for_each(u32 lane_id, StreamId stream_id, EntityWindow window, Visitor&& visitor) const;

private:
    struct Subscription {
        u32 lane_id = kInvalidLane;
        StreamId stream_id = kInvalidStream;
        u32 consumer_id = kInvalidLane;
        TickIndex previous_pinned = kInvalidTick;
        bool reserved = false;
    };

    RelayManager& manager_;
    Array<Subscription> subscriptions_;
    Array<Tick> pinned_;
};

} // namespace whale::relay

#include "whale/relay/Relay.inl"
