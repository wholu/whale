#pragma once

#include "whale/core/Config.h"
#include "whale/net/NetTypes.h"

#include <atomic>
#include <map>
#include <set>
#include <span>
#include <vector>

namespace whale::net {

// ---------------------------------------------------------------------------

// In a stably named subobject stopped and restarted
// in one update can strand the owner's replication; the fix arbitrates the two
// decisions once from the final combined state. Whale has no stably named
// subobjects or parent-index arbitration, so the same-update stop/restart
// arbitration below is the Whale analogue — literal subobject semantics are
// NOT faked here. NetReplication.cpp is intentionally left untouched.
// ---------------------------------------------------------------------------

// the reference models dormancy as a per-channel bit plus a hysteresis flag
// (`Channel.h:74`, `bIsInDormancyHysteresis`). N2 keeps the same three-state
// contract: an awake entity replicates, a going-dormant entity gets one final
// delta, and a dormant entity emits nothing while staying known to clients.
enum class DormancyState : u8 {
    Awake = 0,
    GoingDormant = 1,
    Dormant = 2,
};

inline constexpr u32 kDormancySettleTicks = 1;

class DormancyTracker {
public:
    void add(NetId id);
    void remove(NetId id);
    void clear();

 // Gameplay or physics sleep drives these. `tick` is the current simulation
 // tick; the transition is applied at the next begin_tick so every client's
 // snapshot in the current tick can still carry the final delta.
    void request_dormant(NetId id, u32 tick);
    void request_awake(NetId id, u32 tick);
    void begin_tick(u32 tick);

    [[nodiscard]] DormancyState state(NetId id) const;
    [[nodiscard]] bool is_dormant(NetId id) const;
 // GoingDormant still replicates; Dormant does not.
    [[nodiscard]] bool replicates(NetId id) const;
    [[nodiscard]] u32 changed_tick(NetId id) const;

 // Per-client reliable wake. The server queues a wake only for clients that
 // already know the entity. build_wake_messages keeps returning the same
 // record until acknowledge_wake, which is the reliable retry loop.
    void queue_wake(u32 client_id, NetId id);
    [[nodiscard]] bool wake_pending(u32 client_id, NetId id) const;
    [[nodiscard]] std::vector<NetId> pending_wakes(u32 client_id) const;
    void acknowledge_wake(u32 client_id, NetId id);
 // Set when the wake was acked: the next snapshot must carry a full delta
 // even if the quantized fields did not change.
    [[nodiscard]] bool has_full_delta(u32 client_id, NetId id) const;
    [[nodiscard]] bool take_full_delta(u32 client_id, NetId id);
    void remove_client(u32 client_id);

 // ---- opt-in same-update stop/restart arbitration -----
 // Process-wide switch, default OFF. OFF keeps every path below exactly as
 // before: wake_entity's early return, the wake batch bytes and all legacy
 // counters are unchanged. Physics/gameplay both collapse into set_dormant;
 // when ON the tracker decides ONE transition per tick from the combined
 // requests instead of applying each partial request.
    static void set_same_tick_arbitration_enabled(bool enabled) noexcept {
        arbitration_enabled_.store(enabled, std::memory_order_relaxed);
    }
    [[nodiscard]] static bool same_tick_arbitration_enabled() noexcept {
        return arbitration_enabled_.load(std::memory_order_relaxed);
    }

 // Fires at most once per decided transition (deduped per tick/id). A null
 // observer is the default so the gated path stays allocation-free.
    using ArbitrationObserver = void (*)(NetId id, DormancyState decided, u32 tick);
    static void set_arbitration_observer(ArbitrationObserver observer) noexcept {
        arbitration_observer_ = observer;
    }
    [[nodiscard]] static ArbitrationObserver arbitration_observer() noexcept {
        return arbitration_observer_;
    }

    [[nodiscard]] static u64 dormant_transitions() noexcept {
        return dormant_transitions_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] static u64 wake_records() noexcept {
        return wake_records_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] static u64 stale_wakes_suppressed() noexcept {
        return stale_wakes_suppressed_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] static u64 full_delta_clients() noexcept {
        return full_delta_clients_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] static u64 observer_calls() noexcept {
        return observer_calls_.load(std::memory_order_relaxed);
    }
 // Clears the diagnostic counters and releases the one-shot observer latch;
 // leaves the process-wide switch as-is.
    static void reset_arbitration_counters() noexcept {
        dormant_transitions_.store(0u, std::memory_order_relaxed);
        wake_records_.store(0u, std::memory_order_relaxed);
        stale_wakes_suppressed_.store(0u, std::memory_order_relaxed);
        full_delta_clients_.store(0u, std::memory_order_relaxed);
        observer_calls_.store(0u, std::memory_order_relaxed);
        arbitration_observer_ = nullptr;
    }

private:
    struct Arbitration {
        u32 tick = 0;
        bool active = false;        // this entry has requests for `tick`
        bool saw_start = false;     // an awake/start request this tick
        bool saw_stop = false;      // a dormant/stop request this tick
        bool stale_wake = false;    // a stop->start wake is stale, suppress it
        bool observer_fired = false; // one-shot latch for this tick's decision
    };
    struct Entry {
        DormancyState state = DormancyState::Awake;
        u32 changed_tick = 0;
        Arbitration arb;
    };
    struct ClientWake {
        std::map<NetId, u32> pending;
        std::set<NetId> full_delta;
    };

    void note_arbitration_tick(Entry& entry, u32 tick);
    void fire_observer_once(NetId id, Entry& entry, DormancyState decided, u32 tick);

    std::map<NetId, Entry> entries_;
    std::map<u32, ClientWake> clients_;

 // Process-wide gate state; inline so every translation unit shares one
 // switch, one observer and one set of diagnostics.
    inline static std::atomic<bool> arbitration_enabled_{false};
    inline static std::atomic<u64> dormant_transitions_{0};
    inline static std::atomic<u64> wake_records_{0};
    inline static std::atomic<u64> stale_wakes_suppressed_{0};
    inline static std::atomic<u64> full_delta_clients_{0};
    inline static std::atomic<u64> observer_calls_{0};
    inline static ArbitrationObserver arbitration_observer_ = nullptr;
};

// Reliable lane payload. The batch is `type(u8) + count(u16) + varint id deltas`
// with the first id absolute. A reader rejects trailing bytes.
[[nodiscard]] std::vector<u8> encode_wake_batch(std::span<const NetId> ids);
[[nodiscard]] bool decode_wake_batch(std::span<const u8> payload, std::vector<NetId>& ids);

} // namespace whale::net
