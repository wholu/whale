#include "whale/net/NetDormancy.h"

#include "whale/net/NetBitStream.h"

#include <algorithm>

namespace whale::net {

void DormancyTracker::add(NetId id) {
    entries_.try_emplace(id, Entry{});
}

void DormancyTracker::remove(NetId id) {
    entries_.erase(id);
    for (auto& [client_id, wake] : clients_) {
        (void)client_id;
        wake.pending.erase(id);
        wake.full_delta.erase(id);
    }
}

void DormancyTracker::clear() {
    entries_.clear();
    clients_.clear();
}

void DormancyTracker::note_arbitration_tick(Entry& entry, u32 tick) {
    if (!entry.arb.active || entry.arb.tick != tick) {
        entry.arb = Arbitration{};
        entry.arb.tick = tick;
        entry.arb.active = true;
    }
}

void DormancyTracker::fire_observer_once(NetId id, Entry& entry, DormancyState decided, u32 tick) {
    if (entry.arb.observer_fired) {
        return;
    }
    entry.arb.observer_fired = true;
    observer_calls_.fetch_add(1u, std::memory_order_relaxed);
    if (arbitration_observer_ != nullptr) {
        arbitration_observer_(id, decided, tick);
    }
}

void DormancyTracker::request_dormant(NetId id, u32 tick) {
    Entry& entry = entries_[id];
    if (same_tick_arbitration_enabled()) {
        note_arbitration_tick(entry, tick);
        entry.arb.saw_stop = true;
        if (entry.arb.saw_start) {
            // Start-then-stop in one tick: the restart wins so a wake already
            // emitted for a genuinely dormant entity is not stranded by a stop
            // that immediately follows it. Keep the current (awake) state and
            // commit no GoingDormant transition.
            fire_observer_once(id, entry, entry.state, tick);
            return;
        }
    }
    if (entry.state == DormancyState::Dormant || entry.state == DormancyState::GoingDormant) {
        return;
    }
    entry.state = DormancyState::GoingDormant;
    entry.changed_tick = tick;
}

void DormancyTracker::request_awake(NetId id, u32 tick) {
    Entry& entry = entries_[id];
    if (same_tick_arbitration_enabled()) {
        note_arbitration_tick(entry, tick);
        entry.arb.saw_start = true;
        if (entry.arb.saw_stop && entry.state == DormancyState::GoingDormant) {
            // Stop-then-start before dormancy was reached: the stop never became
            // real, so the wake the host is about to queue is stale. Suppress
            // that batch (and its full-delta latch) and count one suppression.
            entry.arb.stale_wake = true;
            entry.state = DormancyState::Awake;
            entry.changed_tick = tick;
            stale_wakes_suppressed_.fetch_add(1u, std::memory_order_relaxed);
            fire_observer_once(id, entry, DormancyState::Awake, tick);
            return;
        }
    }
    entry.state = DormancyState::Awake;
    entry.changed_tick = tick;
}

void DormancyTracker::begin_tick(u32 tick) {
    for (auto& [id, entry] : entries_) {
        if (entry.state == DormancyState::GoingDormant &&
            tick >= entry.changed_tick + kDormancySettleTicks) {
            entry.state = DormancyState::Dormant;
            entry.changed_tick = tick;
            if (same_tick_arbitration_enabled()) {
                dormant_transitions_.fetch_add(1u, std::memory_order_relaxed);
                fire_observer_once(id, entry, DormancyState::Dormant, tick);
            }
        }
        // A request episode older than this tick is resolved; a later wake can
        // fire a fresh observer decision.
        if (same_tick_arbitration_enabled() && entry.arb.active && entry.arb.tick < tick) {
            entry.arb = Arbitration{};
        }
    }
}

DormancyState DormancyTracker::state(NetId id) const {
    const auto entry = entries_.find(id);
    return entry == entries_.end() ? DormancyState::Awake : entry->second.state;
}

bool DormancyTracker::is_dormant(NetId id) const {
    return state(id) == DormancyState::Dormant;
}

bool DormancyTracker::replicates(NetId id) const {
    return state(id) != DormancyState::Dormant;
}

u32 DormancyTracker::changed_tick(NetId id) const {
    const auto entry = entries_.find(id);
    return entry == entries_.end() ? 0u : entry->second.changed_tick;
}

void DormancyTracker::queue_wake(u32 client_id, NetId id) {
    if (same_tick_arbitration_enabled()) {
        const auto found = entries_.find(id);
        if (found != entries_.end() && found->second.arb.stale_wake) {
            // Stop-then-start in one tick: the entity never reached dormancy,
            // so this wake (and the full delta its ack would latch) is stale.
            return;
        }
    }
    ClientWake& wake = clients_[client_id];
    wake.pending.insert_or_assign(id, 0u);
    if (same_tick_arbitration_enabled()) {
        wake_records_.fetch_add(1u, std::memory_order_relaxed);
    }
}

bool DormancyTracker::wake_pending(u32 client_id, NetId id) const {
    const auto entry = clients_.find(client_id);
    return entry != clients_.end() && entry->second.pending.contains(id);
}

std::vector<NetId> DormancyTracker::pending_wakes(u32 client_id) const {
    std::vector<NetId> ids;
    const auto entry = clients_.find(client_id);
    if (entry == clients_.end()) {
        return ids;
    }
    ids.reserve(entry->second.pending.size());
    for (const auto& [id, tick] : entry->second.pending) {
        (void)tick;
        ids.push_back(id);
    }
    return ids;
}

void DormancyTracker::acknowledge_wake(u32 client_id, NetId id) {
    ClientWake& wake = clients_[client_id];
    if (wake.pending.erase(id) == 0u) {
        return;
    }
    // Wake acked: force one full record so the client cannot keep a stale
    // delta baseline across the dormant gap.
    wake.full_delta.insert(id);
    if (same_tick_arbitration_enabled()) {
        full_delta_clients_.fetch_add(1u, std::memory_order_relaxed);
    }
}

bool DormancyTracker::has_full_delta(u32 client_id, NetId id) const {
    const auto entry = clients_.find(client_id);
    return entry != clients_.end() && entry->second.full_delta.contains(id);
}

bool DormancyTracker::take_full_delta(u32 client_id, NetId id) {
    const auto entry = clients_.find(client_id);
    if (entry == clients_.end()) {
        return false;
    }
    return entry->second.full_delta.erase(id) != 0u;
}

void DormancyTracker::remove_client(u32 client_id) {
    clients_.erase(client_id);
}

std::vector<u8> encode_wake_batch(std::span<const NetId> ids) {
    std::vector<NetId> sorted(ids.begin(), ids.end());
    std::sort(sorted.begin(), sorted.end());

    BitWriter writer;
    writer.write_u8(static_cast<u8>(NetMessageType::Wake));
    writer.write_u16(static_cast<u16>(std::min<usize>(sorted.size(), 0xFFFFu)));
    u32 previous = 0;
    bool first = true;
    for (usize index = 0; index < sorted.size() && index < 0xFFFFu; ++index) {
        const u32 packed = pack_net_id(sorted[index]);
        if (first) {
            writer.write_varint(packed);
            first = false;
        } else {
            writer.write_varint(packed - previous);
        }
        previous = packed;
    }
    return writer.take();
}

bool decode_wake_batch(std::span<const u8> payload, std::vector<NetId>& ids) {
    BitReader reader(payload);
    u8 type = 0;
    u16 count = 0;
    if (!reader.read_u8(type) || type != static_cast<u8>(NetMessageType::Wake) ||
        !reader.read_u16(count)) {
        return false;
    }
    ids.clear();
    ids.reserve(count);
    u32 previous = 0;
    for (u16 index = 0; index < count; ++index) {
        u32 encoded = 0;
        if (!reader.read_varint(encoded)) {
            return false;
        }
        const u32 packed = index == 0u ? encoded : previous + encoded;
        if (packed == 0u) {
            return false;
        }
        previous = packed;
        ids.push_back(unpack_net_id(packed));
    }
    return reader.ok() && reader.at_end();
}

} // namespace whale::net
