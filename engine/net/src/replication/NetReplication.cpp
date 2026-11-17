#include "whale/net/NetReplication.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>

namespace whale::net {

namespace {

constexpr u8 kRecordSpawn = 0;
constexpr u8 kRecordUpdate = 1;
constexpr u8 kRecordDespawn = 2;

constexpr usize kSnapshotHeaderBytes = 1 + 4 + 4 + 4 + 2 + 2 + 2;
// A spawn record is the largest per-entity wire form (kind + id + 61 field bytes), so
// the smallest useful snapshot must carry the header plus one spawn record.
constexpr usize kMinSnapshotPayload = kSnapshotHeaderBytes + 128;
// Snapshots are carried in one packet; the transport ceiling is the upper bound.
constexpr usize kMaxSnapshotPayload = 4096;
constexpr usize kMaxPendingSnapshots = 32;
constexpr u16 kMaxSnapshotChunks = 1024;
// The pending map is a chunk budget, not just a slot count: the first packet of
// a snapshot announces its chunk_count, so 32 pendings claiming kMaxSnapshotChunks
// each would hand a peer a megabyte of string slots from a few hundred bytes of
// packets. Two max-size snapshots must always fit (a baseline can be in flight
// while the next epoch starts), so the budget is twice the largest snapshot;
// small snapshots still fill the map by slot count alone.
constexpr usize kMaxPendingSnapshotChunkUnits = static_cast<usize>(kMaxSnapshotChunks) * 2;
// Consecutive stale/out-of-window snapshots before the client adopts the next one as
// a fresh baseline. Recovers from a lost session epoch or a wrapped tick source
// without a protocol change.
constexpr u32 kResyncRejections = 120;

[[nodiscard]] i32 quantize_length(f32 value) {
    if (!std::isfinite(value)) {
        return 0;
    }
    const f32 clamped = std::clamp(value, -2'000'000.0f, 2'000'000.0f);
    return static_cast<i32>(std::lround(static_cast<f64>(clamped) * 1024.0));
}

[[nodiscard]] i16 quantize_rotation(f32 value) {
    if (!std::isfinite(value)) {
        return 0;
    }
    const f32 clamped = std::clamp(value, -1.0f, 1.0f);
    return static_cast<i16>(std::lround(static_cast<f64>(clamped) * 32767.0));
}

[[nodiscard]] i16 quantize_velocity(f32 value) {
    if (!std::isfinite(value)) {
        return 0;
    }
    const f32 clamped = std::clamp(value, -127.996f, 127.996f);
    return static_cast<i16>(std::lround(static_cast<f64>(clamped) * 256.0));
}

[[nodiscard]] u16 quantize_health(f32 value) {
    if (!std::isfinite(value)) {
        return 0;
    }
    const f32 clamped = std::clamp(value, 0.0f, 1.0f);
    return static_cast<u16>(std::lround(static_cast<f64>(clamped) * 65535.0));
}

[[nodiscard]] detail::QuantizedEntity quantize_state(const NetEntityState& state) {
    detail::QuantizedEntity quantized;
    quantized.position[0] = quantize_length(state.position.x);
    quantized.position[1] = quantize_length(state.position.y);
    quantized.position[2] = quantize_length(state.position.z);

    Quat rotation = state.rotation;
    const f32 length_squared = rotation.length_squared();
    if (length_squared > 1.0e-12f) {
        rotation = rotation.normalized();
    } else {
        rotation = Quat::identity();
    }
    quantized.rotation[0] = quantize_rotation(rotation.x);
    quantized.rotation[1] = quantize_rotation(rotation.y);
    quantized.rotation[2] = quantize_rotation(rotation.z);
    quantized.rotation[3] = quantize_rotation(rotation.w);

    quantized.scale[0] = quantize_length(state.scale.x);
    quantized.scale[1] = quantize_length(state.scale.y);
    quantized.scale[2] = quantize_length(state.scale.z);

    quantized.velocity[0] = quantize_velocity(state.velocity.x);
    quantized.velocity[1] = quantize_velocity(state.velocity.y);
    quantized.velocity[2] = quantize_velocity(state.velocity.z);
    quantized.health = quantize_health(state.health);
    quantized.state = state.state;
    quantized.user_state = state.user_state;
    return quantized;
}

[[nodiscard]] bool same_state(const NetEntityState& lhs, const NetEntityState& rhs) {
    return lhs.position.x == rhs.position.x && lhs.position.y == rhs.position.y &&
           lhs.position.z == rhs.position.z && lhs.rotation.x == rhs.rotation.x &&
           lhs.rotation.y == rhs.rotation.y && lhs.rotation.z == rhs.rotation.z &&
           lhs.rotation.w == rhs.rotation.w && lhs.scale.x == rhs.scale.x && lhs.scale.y == rhs.scale.y &&
           lhs.scale.z == rhs.scale.z && lhs.velocity.x == rhs.velocity.x &&
           lhs.velocity.y == rhs.velocity.y && lhs.velocity.z == rhs.velocity.z && lhs.health == rhs.health &&
           lhs.state == rhs.state && lhs.archetype == rhs.archetype && lhs.owner == rhs.owner &&
           lhs.user_state == rhs.user_state;
}

[[nodiscard]] u8 diff_mask(const detail::QuantizedEntity& current, const detail::QuantizedEntity& baseline) {
    u8 mask = 0;
    for (u32 axis = 0; axis < 3; ++axis) {
        if (current.position[axis] != baseline.position[axis]) {
            mask |= static_cast<u8>(EntityDeltaField::Position);
            break;
        }
    }
    for (u32 index = 0; index < 4; ++index) {
        if (current.rotation[index] != baseline.rotation[index]) {
            mask |= static_cast<u8>(EntityDeltaField::Rotation);
            break;
        }
    }
    for (u32 axis = 0; axis < 3; ++axis) {
        if (current.scale[axis] != baseline.scale[axis]) {
            mask |= static_cast<u8>(EntityDeltaField::Scale);
            break;
        }
    }
    if (current.user_state != baseline.user_state) {
        mask |= static_cast<u8>(EntityDeltaField::UserState);
    }
    for (u32 axis = 0; axis < 3; ++axis) {
        if (current.velocity[axis] != baseline.velocity[axis]) {
            mask |= static_cast<u8>(EntityDeltaField::Velocity);
            break;
        }
    }
    if (current.health != baseline.health) {
        mask |= static_cast<u8>(EntityDeltaField::Health);
    }
    if (current.state != baseline.state) {
        mask |= static_cast<u8>(EntityDeltaField::State);
    }
    return mask;
}

void write_fields(BitWriter& writer, const detail::QuantizedEntity& quantized, u8 mask) {
    if ((mask & static_cast<u8>(EntityDeltaField::Position)) != 0u) {
        writer.write_i32(quantized.position[0]);
        writer.write_i32(quantized.position[1]);
        writer.write_i32(quantized.position[2]);
    }
    if ((mask & static_cast<u8>(EntityDeltaField::Rotation)) != 0u) {
        writer.write_i16(quantized.rotation[0]);
        writer.write_i16(quantized.rotation[1]);
        writer.write_i16(quantized.rotation[2]);
        writer.write_i16(quantized.rotation[3]);
    }
    if ((mask & static_cast<u8>(EntityDeltaField::Scale)) != 0u) {
        writer.write_i32(quantized.scale[0]);
        writer.write_i32(quantized.scale[1]);
        writer.write_i32(quantized.scale[2]);
    }
    if ((mask & static_cast<u8>(EntityDeltaField::UserState)) != 0u) {
        writer.write_u32(quantized.user_state);
    }
    if ((mask & static_cast<u8>(EntityDeltaField::Velocity)) != 0u) {
        writer.write_i16(quantized.velocity[0]);
        writer.write_i16(quantized.velocity[1]);
        writer.write_i16(quantized.velocity[2]);
    }
    if ((mask & static_cast<u8>(EntityDeltaField::Health)) != 0u) {
        writer.write_u16(quantized.health);
    }
    if ((mask & static_cast<u8>(EntityDeltaField::State)) != 0u) {
        writer.write_u8(quantized.state);
    }
}

bool read_fields(BitReader& reader, detail::QuantizedEntity& quantized, u8 mask) {
    if ((mask & static_cast<u8>(EntityDeltaField::Position)) != 0u) {
        if (!reader.read_i32(quantized.position[0]) || !reader.read_i32(quantized.position[1]) ||
            !reader.read_i32(quantized.position[2])) {
            return false;
        }
    }
    if ((mask & static_cast<u8>(EntityDeltaField::Rotation)) != 0u) {
        if (!reader.read_i16(quantized.rotation[0]) || !reader.read_i16(quantized.rotation[1]) ||
            !reader.read_i16(quantized.rotation[2]) || !reader.read_i16(quantized.rotation[3])) {
            return false;
        }
    }
    if ((mask & static_cast<u8>(EntityDeltaField::Scale)) != 0u) {
        if (!reader.read_i32(quantized.scale[0]) || !reader.read_i32(quantized.scale[1]) ||
            !reader.read_i32(quantized.scale[2])) {
            return false;
        }
    }
    if ((mask & static_cast<u8>(EntityDeltaField::UserState)) != 0u) {
        if (!reader.read_u32(quantized.user_state)) {
            return false;
        }
    }
    if ((mask & static_cast<u8>(EntityDeltaField::Velocity)) != 0u) {
        if (!reader.read_i16(quantized.velocity[0]) || !reader.read_i16(quantized.velocity[1]) ||
            !reader.read_i16(quantized.velocity[2])) {
            return false;
        }
    }
    if ((mask & static_cast<u8>(EntityDeltaField::Health)) != 0u) {
        if (!reader.read_u16(quantized.health)) {
            return false;
        }
    }
    if ((mask & static_cast<u8>(EntityDeltaField::State)) != 0u) {
        if (!reader.read_u8(quantized.state)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] NetEntityState state_from_quantized(const detail::QuantizedEntity& quantized) {
    NetEntityState state;
    state.position = Vec3(static_cast<f32>(quantized.position[0]) * kPositionQuantum,
                          static_cast<f32>(quantized.position[1]) * kPositionQuantum,
                          static_cast<f32>(quantized.position[2]) * kPositionQuantum);
    Quat rotation(static_cast<f32>(quantized.rotation[0]) * kRotationQuantum,
                  static_cast<f32>(quantized.rotation[1]) * kRotationQuantum,
                  static_cast<f32>(quantized.rotation[2]) * kRotationQuantum,
                  static_cast<f32>(quantized.rotation[3]) * kRotationQuantum);
    state.rotation = rotation.length_squared() > 1.0e-12f ? rotation.normalized() : Quat::identity();
    state.scale = Vec3(static_cast<f32>(quantized.scale[0]) * kPositionQuantum,
                       static_cast<f32>(quantized.scale[1]) * kPositionQuantum,
                       static_cast<f32>(quantized.scale[2]) * kPositionQuantum);
    state.velocity = Vec3(static_cast<f32>(quantized.velocity[0]) * kVelocityQuantum,
                          static_cast<f32>(quantized.velocity[1]) * kVelocityQuantum,
                          static_cast<f32>(quantized.velocity[2]) * kVelocityQuantum);
    state.health = static_cast<f32>(quantized.health) * kHealthQuantum;
    state.state = quantized.state;
    state.user_state = quantized.user_state;
    return state;
}

[[nodiscard]] f32 xz_distance(Vec3 lhs, Vec3 rhs) {
    const f32 dx = lhs.x - rhs.x;
    const f32 dz = lhs.z - rhs.z;
    return std::sqrt(dx * dx + dz * dz);
}

[[nodiscard]] usize update_payload_size(u8 mask) {
    usize size = 1u; // mask
    if ((mask & static_cast<u8>(EntityDeltaField::Position)) != 0u) {
        size += 12u;
    }
    if ((mask & static_cast<u8>(EntityDeltaField::Rotation)) != 0u) {
        size += 8u;
    }
    if ((mask & static_cast<u8>(EntityDeltaField::Scale)) != 0u) {
        size += 12u;
    }
    if ((mask & static_cast<u8>(EntityDeltaField::UserState)) != 0u) {
        size += 4u;
    }
    if ((mask & static_cast<u8>(EntityDeltaField::Velocity)) != 0u) {
        size += 6u;
    }
    if ((mask & static_cast<u8>(EntityDeltaField::Health)) != 0u) {
        size += 2u;
    }
    if ((mask & static_cast<u8>(EntityDeltaField::State)) != 0u) {
        size += 1u;
    }
    return size;
}

} // namespace

NetId NetIdAllocator::allocate() {
    if (next_slot_ > kNetIdSlotMask) {
        next_slot_ = 1;
        ++generation_;
        if (generation_ > kNetIdGenerationMask) {
            generation_ = 1;
        }
    }
    const NetId id(next_slot_++, generation_);
    ++allocated_;
    return id;
}

ReplicationServer::ReplicationServer(u32 schema_hash, usize max_payload)
    : schema_hash_(schema_hash),
      max_payload_(std::clamp(max_payload, kMinSnapshotPayload, kMaxSnapshotPayload)) {}

NetId ReplicationServer::spawn(const NetEntityState& state) {
    const NetId id = allocator_.allocate();
    entities_.insert_or_assign(id, state);
    dirty_.insert(id);

    // dirty tracker. No mark is posted here; spawn already lands in dirty_.
    if (slot_tracking_) {
        (void)dirty_slots_.assign_slot(id);
    }
    dormancy_.add(id);
    grid_dirty_ = true;
    return id;
}

bool ReplicationServer::update(NetId id, const NetEntityState& state) {
    const auto entry = entities_.find(id);
    if (entry == entities_.end()) {
        return false;
    }
    if (same_state(entry->second, state)) {
        return true;
    }
    entry->second = state;
    dirty_.insert(id);

    // still carries an older generation is released (and its marks cleared)
    // before being re-bound, so marks cannot leak across a recycled slot.
    if (slot_tracking_) {
        (void)dirty_slots_.refresh_slot(id);
    }
    grid_dirty_ = true;
    return true;
}

bool ReplicationServer::despawn(NetId id) {
    const auto entry = entities_.find(id);
    if (entry == entities_.end()) {
        return false;
    }
    entities_.erase(entry);
    dirty_.erase(id);

    // generation is counted stale instead of reaching a recycled entity.
    if (slot_tracking_) {
        (void)dirty_slots_.release_slot(id);
    }
    hidden_.erase(id);
    always_relevant_.erase(id);
    gameplay_priority_.erase(id);
    entity_team_.erase(id);
    dormancy_.remove(id);
    grid_dirty_ = true;
    return true;
}

void ReplicationServer::mark_dirty(NetId id) {

    // id that no longer exists, so a late/stale mark is counted rather than
    // silently dropped. The global dirty set keeps its exact existing gate.
    if (slot_tracking_) {
        (void)dirty_slots_.mark(id, static_cast<NetDirtySlots::Bits>(kAllEntityDeltaFields));
    }
    if (entities_.contains(id)) {
        dirty_.insert(id);
    }
}

u64 ReplicationServer::stale_mark_rejections() const noexcept {
    return dirty_slots_.stale_mark_rejections();
}

u64 ReplicationServer::locked_mark_rejections() const noexcept {
    return dirty_slots_.locked_mark_rejections();
}

u64 ReplicationServer::collected_marks() const noexcept { return dirty_slots_.collected_marks(); }

u64 ReplicationServer::lost_marks() const noexcept { return dirty_slots_.lost_marks(); }

bool ReplicationServer::contains(NetId id) const {
    return entities_.contains(id);
}

const NetEntityState* ReplicationServer::find(NetId id) const {
    const auto entry = entities_.find(id);
    return entry == entities_.end() ? nullptr : &entry->second;
}

void ReplicationServer::add_client(u32 client_id) {
    clients_.try_emplace(client_id);
    // One collect inbox per subscriber. Harmless while tracking is off: no
    // slots exist, so no cells are created.
    dirty_slots_.add_subscriber(client_id);
}

void ReplicationServer::remove_client(u32 client_id) {
    clients_.erase(client_id);
    dirty_slots_.remove_subscriber(client_id);
    bandwidth_.remove_client(client_id);
    dormancy_.remove_client(client_id);
}

bool ReplicationServer::has_client(u32 client_id) const {
    return clients_.contains(client_id);
}

u32 ReplicationServer::acked_tick(u32 client_id) const {
    const auto entry = clients_.find(client_id);
    return entry == clients_.end() ? 0xFFFFFFFFu : entry->second.acked_tick;
}

u32 ReplicationServer::baseline_entity_count(u32 client_id, u32 tick) const {
    const auto entry = clients_.find(client_id);
    if (entry == clients_.end()) {
        return 0;
    }
    const u32 slot = tick % kBaselineRingSize;
    if (entry->second.ring_tick[slot] != tick) {
        return 0;
    }
    return static_cast<u32>(entry->second.ring[slot].size());
}

const std::map<NetId, detail::QuantizedEntity>*
ReplicationServer::baseline_for(const ClientState& client) const {
    if (client.acked_tick == 0xFFFFFFFFu) {
        return nullptr;
    }
    const u32 slot = client.acked_tick % kBaselineRingSize;
    if (client.ring_tick[slot] != client.acked_tick) {
        return nullptr;
    }
    return &client.ring[slot];
}

void ReplicationServer::store_baseline(ClientState& client, u32 tick, std::span<const SnapshotRecord> sent) {
    const u32 slot = tick % kBaselineRingSize;
    // The baseline advances only for records actually written into a snapshot.
    // Interest culling, dormancy, and byte-budget deferral therefore cannot
    // silently swallow a state change; the next build still diffs against the
    // last state the client was told about.
    std::map<NetId, detail::QuantizedEntity> next;
    if (const auto* baseline = baseline_for(client)) {
        next = *baseline;
    }
    for (const SnapshotRecord& record : sent) {
        if (record.kind == kRecordDespawn) {
            next.erase(record.id);
        } else {
            next.insert_or_assign(record.id, record.quantized);
        }
    }
    client.ring[slot] = std::move(next);
    client.ring_tick[slot] = tick;
}

void ReplicationServer::recompute_dirty(ClientState& client) {
    client.dirty.clear();
    const std::map<NetId, detail::QuantizedEntity>* baseline = baseline_for(client);
    for (const auto& [id, state] : entities_) {
        if (baseline == nullptr) {
            client.dirty.insert(id);
            continue;
        }
        const auto entry = baseline->find(id);
        if (entry == baseline->end() || !(quantize_state(state) == entry->second)) {
            client.dirty.insert(id);
        }
    }
}

std::vector<std::vector<u8>> ReplicationServer::build_snapshot(u32 client_id, u32 tick) {
    ClientState& client = clients_[client_id];
    client.last_record_count = 0u;
    client.send_rate_counters = SendRateCounters{};
    if (client.last_build_tick != tick) {
        client.last_build_tick = tick;
        client.bytes_this_tick = 0u;
        bandwidth_.begin_tick(client_id);
    }

    // port: pump the pre-existing opt-in enforcement observer
    // once per client build. The cap was already scaled by the active
    // proportion in apply_bandwidth_cap(), so kbps() (bytes_per_second *
    // 8 / 1000) is the new allotment. With no observer installed this is a
    // no-op, and steady ticks do not re-push an unchanged allotment.
    bandwidth_.notify_if_needed(client_id, bandwidth_.kbps());

    if (grid_dirty_) {
        std::vector<InterestEntity> extract;
        extract.reserve(entities_.size());
        for (const auto& [id, state] : entities_) {
            extract.push_back(InterestEntity{id, state.position});
        }
        interest_grid_.rebuild(extract, interest_);
        grid_dirty_ = false;
    }


    // the global dirty union. The union below is intentionally left untouched,
    // so opting in is additive only and cannot change which records are built.
    if (slot_tracking_) {
        // pack the batch into caller-
        // owned fixed storage instead of allocating a snapshot vector per
        // client per tick. Whale has no Iris prioritizer buckets/protocols, so
        // inbox cells are the analogue and the u16 start/count descriptors are
        // a fixed array; all guard/release work stays on this game-thread
        // collect path. This is a host-side allocation removal, not a wire
        // change. Overflow falls back to the legacy collect() below.
        if (NetDirtySlots::packed_collect_enabled()) {
            constexpr usize kPackedCapacity = 128u;
            std::array<NetDirtySlots::CollectedMark, kPackedCapacity> mark_storage{};
            std::array<NetDirtySlots::Cell*, kPackedCapacity> cell_storage{};
            std::array<NetDirtySlots::PackedBucket, kPackedCapacity> bucket_storage{};
            NetDirtySlots::PackedBatch batch{
                std::span<NetDirtySlots::CollectedMark>(mark_storage.data(), mark_storage.size()),
                std::span<NetDirtySlots::Cell*>(cell_storage.data(), cell_storage.size()),
                std::span<NetDirtySlots::PackedBucket>(bucket_storage.data(), bucket_storage.size())};
            (void)dirty_slots_.collect_into(
                client_id, batch, [this, &client](std::span<const NetDirtySlots::CollectedMark> marks) {
                    for (const NetDirtySlots::CollectedMark& mark : marks) {
                        if (entities_.contains(mark.id)) {
                            client.dirty.insert(mark.id);
                        }
                    }
                });
        } else {
            // Byte-identical legacy path while the process-wide gate is OFF.
            (void)dirty_slots_.collect(client_id, [this, &client](const NetDirtySlots::CollectedMark& mark) {
                if (entities_.contains(mark.id)) {
                    client.dirty.insert(mark.id);
                }
            });
        }
    }

    for (const NetId id : dirty_) {
        client.dirty.insert(id);
    }

    const std::map<NetId, detail::QuantizedEntity>* baseline = baseline_for(client);

    struct Candidate {
        SnapshotRecord record{};
        PriorityInput priority{};
        bool force_full = false;
    };
    std::vector<Candidate> candidates;

    // Despawns are known-state cleanup and bypass interest/dormancy. They get
    // first claim on the byte budget so a client never keeps a ghost. Candidates come
    // from the union of the acked baseline and everything this client has been sent:
    // a lost ack for a spawn would otherwise hide the entity from the baseline and
    // leave a permanent ghost after it is despawned.
    {
        std::vector<NetId> despawn_ids;
        if (baseline != nullptr) {
            despawn_ids.reserve(baseline->size() + client.known.size());
            for (const auto& [id, quantized] : *baseline) {
                (void)quantized;
                despawn_ids.push_back(id);
            }
        } else {
            despawn_ids.reserve(client.known.size());
        }
        for (const NetId id : client.known) {
            despawn_ids.push_back(id);
        }
        std::sort(despawn_ids.begin(), despawn_ids.end());
        despawn_ids.erase(std::unique(despawn_ids.begin(), despawn_ids.end()), despawn_ids.end());
        candidates.reserve(despawn_ids.size() + client.dirty.size());
        for (const NetId id : despawn_ids) {
            if (entities_.contains(id)) {
                continue;
            }
            Candidate candidate;
            candidate.record.id = id;
            candidate.record.kind = kRecordDespawn;
            candidate.priority.id = id;
            candidate.priority.distance = 0.0f;
            candidate.priority.age_ticks = tick + 1u;
            candidate.priority.gameplay = 1'000'000; // despawns claim the budget first
            candidates.push_back(candidate);
        }
    }

    const std::vector<NetId> relevant = gather_relevant(client);
    for (const NetId id : relevant) {
        const auto entity = entities_.find(id);
        if (entity == entities_.end()) {
            continue;
        }
        const bool force_full = dormancy_.has_full_delta(client_id, id);

        Candidate candidate;
        candidate.record.id = id;
        candidate.force_full = force_full;
        if (baseline == nullptr) {
            candidate.record.kind = kRecordSpawn;
            candidate.record.state = entity->second;
            candidate.record.quantized = quantize_state(entity->second);
        } else {
            const auto previous = baseline->find(id);
            const detail::QuantizedEntity quantized = quantize_state(entity->second);
            const auto sent_archetype = client.sent_archetype.find(id);
            const auto sent_owner = client.sent_owner.find(id);
            const bool identity_changed = sent_archetype == client.sent_archetype.end() ||
                                          sent_owner == client.sent_owner.end() ||
                                          sent_archetype->second != entity->second.archetype ||
                                          sent_owner->second != entity->second.owner;
            if (previous == baseline->end() || identity_changed) {
                candidate.record.kind = kRecordSpawn;
                candidate.record.state = entity->second;
                candidate.record.quantized = quantized;
            } else if (force_full) {
                candidate.record.kind = kRecordUpdate;
                candidate.record.mask = kAllEntityDeltaFields;
                candidate.record.quantized = quantized;
            } else {
                const u8 mask = diff_mask(quantized, previous->second);
                if (mask == 0u) {
                    continue;
                }
                candidate.record.kind = kRecordUpdate;
                candidate.record.mask = mask;
                candidate.record.quantized = quantized;
            }
        }

        const auto sent = client.last_sent_tick.find(id);
        candidate.priority.id = id;
        candidate.priority.distance =
            client.has_viewpoint ? xz_distance(client.viewpoint, entity->second.position) : 0.0f;
        candidate.priority.age_ticks =
            sent == client.last_sent_tick.end() || tick < sent->second ? tick + 1u : tick - sent->second;
        const auto gameplay = gameplay_priority_.find(id);
        candidate.priority.gameplay = gameplay == gameplay_priority_.end() ? 0 : gameplay->second;
        const auto always = always_relevant_.find(id);
        candidate.priority.always_relevant = always != always_relevant_.end() && always->second;
        candidate.priority.owned = client.player_id != 0u && entity->second.owner == client.player_id;

        // Send-rate LOD gates *updates of known entities* only. A spawn, a forced
        // full record, a despawn, an owned pawn and anything flagged always
        // relevant all bypass it: a client must never be made to wait for the
        // first sent frame of an object it does not have, and must never lose its
        // own character or a quest target to a scheduler.
        if (send_rate_.enabled && candidate.record.kind == kRecordUpdate && !force_full &&
            !candidate.priority.always_relevant && !candidate.priority.owned) {
            const SendBucket bucket = send_bucket(candidate.priority.distance, send_rate_.ladder);
            if (bucket == SendBucket::Near) {
                ++client.send_rate_counters.near;
            } else if (bucket == SendBucket::Mid) {
                ++client.send_rate_counters.mid;
            } else {
                ++client.send_rate_counters.far;
            }
            if (!send_due(id, tick, send_interval(bucket, send_rate_.ladder))) {
                // Not dropped: `last_sent_tick` is untouched, so the priority age
                // keeps climbing and the entity climbs the ordering until its turn.
                ++client.send_rate_counters.suppressed;
                continue;
            }
        }
        candidates.push_back(candidate);
    }

    // Priority is deterministic: score descending, packed NetId ascending.
    std::stable_sort(candidates.begin(), candidates.end(),
                     [this](const Candidate& lhs, const Candidate& rhs) {
                         const i64 lhs_score = priority_score(lhs.priority, weights_);
                         const i64 rhs_score = priority_score(rhs.priority, weights_);
                         if (lhs_score != rhs_score) {
                             return lhs_score > rhs_score;
                         }
                         return pack_net_id(lhs.record.id) < pack_net_id(rhs.record.id);
                     });

    // Round-robin inside equal-priority runs. Sorting remains the primary
    // scheduling rule; the cursor only decides which tied entity gets the first
    // claim on a tight budget, so a fixed NetId order cannot starve a peer.
    if (schedule_.round_robin && candidates.size() > 1u) {
        const u32 step = std::max(1u, schedule_.round_robin_step);
        usize begin = 0;
        while (begin < candidates.size()) {
            const i64 score = priority_score(candidates[begin].priority, weights_);
            usize end = begin + 1u;
            while (end < candidates.size() && priority_score(candidates[end].priority, weights_) == score) {
                ++end;
            }
            const usize count = end - begin;
            if (count > 1u) {
                const usize offset =
                    static_cast<usize>((static_cast<u64>(client.round_robin_cursor) * step) % count);
                std::rotate(candidates.begin() + static_cast<std::ptrdiff_t>(begin),
                            candidates.begin() + static_cast<std::ptrdiff_t>(begin + offset),
                            candidates.begin() + static_cast<std::ptrdiff_t>(end));
            }
            begin = end;
        }
        ++client.round_robin_cursor;
    }

    // Selection respects both the per-snapshot payload cap and the per-client
    // byte budget. A record that does not fit is deferred whole; it is never
    // split, and age priority lifts it on a later tick.
    const bool unlimited = bandwidth_.unlimited();
    const u32 tick_budget = unlimited ? 0u : bandwidth_.remaining(client_id);
    const usize payload_cap =
        unlimited ? max_payload_ : std::min<usize>(max_payload_, bandwidth_.max_payload());
    const usize record_budget = payload_cap > kSnapshotHeaderBytes ? payload_cap - kSnapshotHeaderBytes : 0;

    std::vector<std::vector<Candidate>> groups;
    std::vector<Candidate> selected;
    usize wire_used = 0;
    usize group_bytes = kSnapshotHeaderBytes;
    for (const Candidate& candidate : candidates) {
        // Spawn carries archetype, owner, and every quantized field:
        // 4 + 4 + (12 pos + 8 rot + 12 scale + 4 user + 6 velocity + 2 health + 1 state).
        const usize payload_bytes =
            candidate.record.kind == kRecordSpawn
                ? 4u + 4u + 53u
                : (candidate.record.kind == kRecordUpdate ? update_payload_size(candidate.record.mask) : 0u);
        // Conservative record estimate: kind + 5-byte id delta + payload.
        const usize record_bytes = 1u + 5u + payload_bytes;

        if (groups.empty()) {
            groups.emplace_back();
            wire_used = kPacketHeaderSize + kSnapshotHeaderBytes;
        }
        if (!groups.back().empty() && group_bytes + record_bytes > record_budget) {
            // Start another chunk when the current one is full; the payload cap
            // is per snapshot message, not per tick.
            groups.emplace_back();
            group_bytes = kSnapshotHeaderBytes;
            wire_used += kPacketHeaderSize + kSnapshotHeaderBytes;
        }
        const bool payload_overflow =
            groups.back().empty() ? record_bytes > record_budget : group_bytes + record_bytes > record_budget;
        const bool wire_overflow = !unlimited && wire_used + record_bytes > tick_budget;
        if (payload_overflow || wire_overflow) {
            if (groups.back().empty()) {
                groups.pop_back();
            }
            break;
        }
        groups.back().push_back(candidate);
        group_bytes += record_bytes;
        wire_used += record_bytes;
        selected.push_back(candidate);
    }

    if (groups.empty() && (unlimited || tick_budget >= kPacketHeaderSize + kSnapshotHeaderBytes)) {
        groups.emplace_back();
    }

    // Wire order is ascending NetId because the record id is delta-encoded.
    for (auto& group : groups) {
        std::sort(group.begin(), group.end(), [](const Candidate& lhs, const Candidate& rhs) {
            return pack_net_id(lhs.record.id) < pack_net_id(rhs.record.id);
        });
    }

    const u32 baseline_tick = baseline == nullptr ? 0xFFFFFFFFu : client.acked_tick;
    std::vector<std::vector<u8>> chunks;
    chunks.reserve(groups.size());
    for (usize group_index = 0; group_index < groups.size(); ++group_index) {
        BitWriter writer;
        writer.write_u8(static_cast<u8>(NetMessageType::Snapshot));
        writer.write_u32(tick);
        writer.write_u32(baseline_tick);
        writer.write_u32(schema_hash_);
        writer.write_u16(static_cast<u16>(group_index));
        writer.write_u16(static_cast<u16>(groups.size()));
        writer.write_u16(static_cast<u16>(groups[group_index].size()));

        u32 previous_id = 0;
        for (const Candidate& candidate : groups[group_index]) {
            const SnapshotRecord& record = candidate.record;
            const u32 packed = pack_net_id(record.id);
            writer.write_u8(record.kind);
            writer.write_varint(packed - previous_id);
            if (record.kind == kRecordSpawn) {
                writer.write_u32(record.state.archetype);
                writer.write_u32(record.state.owner);
                write_fields(writer, record.quantized, kAllEntityDeltaFields);
            } else if (record.kind == kRecordUpdate) {
                writer.write_u8(record.mask);
                write_fields(writer, record.quantized, record.mask);
            }
            previous_id = packed;
        }
        chunks.push_back(writer.take());
    }

    std::vector<SnapshotRecord> sent_records;
    sent_records.reserve(selected.size());
    for (const Candidate& candidate : selected) {
        sent_records.push_back(candidate.record);
        if (candidate.record.kind == kRecordDespawn) {
            client.known.erase(candidate.record.id);
            client.last_sent_tick.erase(candidate.record.id);
            client.full_sent_tick.erase(candidate.record.id);
            client.sent_archetype.erase(candidate.record.id);
            client.sent_owner.erase(candidate.record.id);
        } else {
            client.known.insert(candidate.record.id);
            client.last_sent_tick.insert_or_assign(candidate.record.id, tick);
            if (candidate.record.kind == kRecordSpawn) {
                client.sent_archetype.insert_or_assign(candidate.record.id, candidate.record.state.archetype);
                client.sent_owner.insert_or_assign(candidate.record.id, candidate.record.state.owner);
            }
            if (candidate.force_full) {
                // Retried until the snapshot carrying it is acked; a lost
                // snapshot must not consume the one full delta after a wake.
                client.full_sent_tick.insert_or_assign(candidate.record.id, tick);
            }
        }
    }
    client.last_record_count = static_cast<u32>(sent_records.size());
    client.last_sent_ids.clear();
    client.last_sent_ids.reserve(selected.size());
    for (const Candidate& candidate : selected) {
        client.last_sent_ids.push_back(candidate.record.id);
    }

    for (const std::vector<u8>& chunk : chunks) {
        const u32 wire_bytes = static_cast<u32>(chunk.size() + kPacketHeaderSize);
        client.bytes_this_tick += wire_bytes;
        client.bytes_total += wire_bytes;
        (void)bandwidth_.consume(client_id, wire_bytes);
    }

    store_baseline(client, tick, sent_records);
    return chunks;
}

InterestView ReplicationServer::view_for(const ClientState& client) const {
    InterestView view;
    view.has_viewpoint = client.has_viewpoint;
    view.position = client.viewpoint;
    view.forward = client.forward;
    return view;
}

bool ReplicationServer::team_relevant(const ClientState& client, NetId id) const {
    if (team_relevance_ == TeamRelevance::All) {
        return true;
    }
    const auto entry = entity_team_.find(id);
    if (entry == entity_team_.end() || entry->second == 0u || client.team_id == 0u) {
        // Unassigned teams are neutral. A client without a team never loses
        // entities merely because the server started tagging them.
        return true;
    }
    if (team_relevance_ == TeamRelevance::SameTeam) {
        return entry->second == client.team_id;
    }
    return entry->second != client.team_id;
}

bool ReplicationServer::entity_relevant(const ClientState& client, NetId id,
                                        const NetEntityState& state) const {
    const auto hidden = hidden_.find(id);
    if (hidden != hidden_.end() && hidden->second) {
        return false;
    }
    if (!dormancy_.replicates(id)) {
        return false;
    }
    if (client.player_id != 0u && state.owner == client.player_id) {
        return true;
    }
    const auto always = always_relevant_.find(id);
    if (always != always_relevant_.end() && always->second) {
        return true;
    }
    if (client.pvs && !client.pvs(id)) {
        return false;
    }
    if (!team_relevant(client, id)) {
        return false;
    }
    InterestSettings scaled = interest_;
    scaled.radius *= client.interest_scale;
    scaled.leave_radius *= client.interest_scale;
    return interest_relevant(InterestEntity{id, state.position}, view_for(client), scaled,
                             client.known.contains(id), false, false);
}

std::vector<NetId> ReplicationServer::gather_relevant(const ClientState& client) const {
    std::set<NetId> relevant;
    const InterestView view = view_for(client);
    if (!view.has_viewpoint) {
        for (const auto& [id, state] : entities_) {
            (void)state;
            if (!client.pvs || client.pvs(id)) {
                relevant.insert(id);
            }
        }
    } else {
        InterestSettings query_settings = interest_;
        query_settings.radius = std::max(interest_.radius, interest_.leave_radius) * client.interest_scale;
        std::vector<NetId> candidates;
        candidates.reserve(entities_.size());
        interest_grid_.query(view, query_settings, candidates, interest_occlusion_);
        for (const NetId id : candidates) {
            if (client.pvs && !client.pvs(id)) {
                continue;
            }
            const auto entity = entities_.find(id);
            if (entity != entities_.end()) {
                relevant.insert(id);
            }
        }
        // Always-relevant entities may have no meaningful transform, and owned
        // characters bypass distance so a player never loses their own pawn.
        for (const auto& [id, value] : always_relevant_) {
            if (value && entities_.contains(id)) {
                relevant.insert(id);
            }
        }
        if (client.player_id != 0u) {
            for (const auto& [id, state] : entities_) {
                if (state.owner == client.player_id) {
                    relevant.insert(id);
                }
            }
        }
    }

    std::vector<NetId> result;
    result.reserve(relevant.size());
    for (const NetId id : relevant) {
        const auto entity = entities_.find(id);
        if (entity == entities_.end()) {
            continue;
        }
        if (entity_relevant(client, id, entity->second)) {
            result.push_back(id);
        }
    }
    return result;
}

void ReplicationServer::begin_tick(u32 tick) {
    dormancy_.begin_tick(tick);
    std::vector<InterestEntity> extract;
    extract.reserve(entities_.size());
    for (const auto& [id, state] : entities_) {
        extract.push_back(InterestEntity{id, state.position});
    }
    interest_grid_.rebuild(extract, interest_);
    grid_dirty_ = false;
}

void ReplicationServer::configure_interest(const InterestSettings& settings) {
    interest_ = settings;
    grid_dirty_ = true;
}

void ReplicationServer::set_client_pvs(u32 client_id, InterestPvs pvs) {
    clients_[client_id].pvs = std::move(pvs);
}

bool ReplicationServer::has_client_pvs(u32 client_id) const {
    const auto client = clients_.find(client_id);
    return client != clients_.end() && static_cast<bool>(client->second.pvs);
}

void ReplicationServer::set_interest_occlusion(InterestOcclusion occlusion) {
    interest_occlusion_ = std::move(occlusion);
}

void ReplicationServer::set_send_rate(const SendRateSettings& settings) {
    send_rate_ = settings;
}

SendRateCounters ReplicationServer::send_rate_counters(u32 client_id) const {
    const auto client = clients_.find(client_id);
    return client == clients_.end() ? SendRateCounters{} : client->second.send_rate_counters;
}

bool ReplicationServer::set_client_interest_scale(u32 client_id, f32 scale) {
    const auto client = clients_.find(client_id);
    if (client == clients_.end() || !std::isfinite(scale)) {
        return false;
    }
    client->second.interest_scale = std::clamp(scale, 0.1f, 4.0f);
    return true;
}

f32 ReplicationServer::client_interest_scale(u32 client_id) const {
    const auto client = clients_.find(client_id);
    return client == clients_.end() ? 1.0f : client->second.interest_scale;
}

void ReplicationServer::set_client_viewpoint(u32 client_id, Vec3 position, Vec3 forward) {
    ClientState& client = clients_[client_id];
    client.viewpoint = position;
    client.forward = forward;
    client.has_viewpoint = true;
}

void ReplicationServer::clear_client_viewpoint(u32 client_id) {
    clients_[client_id].has_viewpoint = false;
}

bool ReplicationServer::has_client_viewpoint(u32 client_id) const {
    const auto entry = clients_.find(client_id);
    return entry != clients_.end() && entry->second.has_viewpoint;
}

void ReplicationServer::set_client_player(u32 client_id, u32 player_id) {
    clients_[client_id].player_id = player_id;
}

void ReplicationServer::set_always_relevant(NetId id, bool value) {
    if (value) {
        always_relevant_[id] = true;
    } else {
        always_relevant_.erase(id);
    }
}

void ReplicationServer::set_hidden(NetId id, bool value) {
    if (value) {
        hidden_[id] = true;
    } else {
        hidden_.erase(id);
    }
}

bool ReplicationServer::is_hidden(NetId id) const {
    const auto entry = hidden_.find(id);
    return entry != hidden_.end() && entry->second;
}

void ReplicationServer::set_gameplay_priority(NetId id, i32 value) {
    if (value == 0) {
        gameplay_priority_.erase(id);
    } else {
        gameplay_priority_[id] = value;
    }
}

void ReplicationServer::set_priority_weights(const PriorityWeights& weights) {
    weights_ = weights;
}

void ReplicationServer::set_bandwidth_budget(BandwidthSettings settings) {
    bandwidth_settings_ = settings;
    // "Bandwidth changed" is the legacy recompute trigger; previously this was
    // an unconditional configure(). Scaling by the active proportion is
    // additive and a no-op with the default proportions.
    apply_bandwidth_cap();
}

void ReplicationServer::apply_bandwidth_cap() {
    const bool idle = distribution_state_ == DistributionState::IdleGameplay;
    const u32 effective_cap = bandwidth_settings_.cap_for(idle);
    BandwidthSettings effective = bandwidth_settings_;
    effective.bytes_per_second = effective_cap;
    bandwidth_.configure(effective);
    applied_cap_ = effective_cap;
    // The latch records "cap changed or state changed since last recompute".
    // Consuming it here means a second, identical state setter is inert.
    distribution_state_changed_ = false;
}

// a distribution
// state change forces an observer push, stores the new state, latches the
// change and redistributes the budget. Whale deviations: no cvar presets (the
// kbps argument comes from bytes_per_second * 8 / 1000) and single-threaded
// state (the latch is a plain bool).
void ReplicationServer::set_distribution_gameplay_state(DistributionState state) {
    if (state == distribution_state_) {
        return;
    }
    distribution_state_ = state;
    distribution_state_changed_ = true;
    // Redistribute now. configure() re-arms the observer's force flag, so the
    // next notify_if_needed() push carries the new allotment even when the
    // numeric cap happens to be identical.
    apply_bandwidth_cap();
}

void ReplicationServer::set_team_relevance(TeamRelevance mode) {
    team_relevance_ = mode;
}

void ReplicationServer::set_client_team(u32 client_id, u32 team_id) {
    clients_[client_id].team_id = team_id;
}

void ReplicationServer::set_entity_team(NetId id, u32 team_id) {
    if (team_id == 0u) {
        entity_team_.erase(id);
    } else {
        entity_team_[id] = team_id;
    }
}

void ReplicationServer::set_schedule_settings(const ReplicationScheduleSettings& settings) {
    schedule_ = settings;
}

void ReplicationServer::wake_entity(NetId id, u32 tick) {
    const DormancyState before = dormancy_.state(id);
    dormancy_.request_awake(id, tick);
    if (before == DormancyState::Awake) {
        return;
    }
    for (auto& [client_id, client] : clients_) {
        if (client.known.contains(id)) {
            dormancy_.queue_wake(client_id, id);
        }
    }
}

void ReplicationServer::set_dormant(NetId id, bool dormant, u32 tick) {
    if (!entities_.contains(id)) {
        return;
    }
    if (dormant) {
        dormancy_.request_dormant(id, tick);
    } else {
        wake_entity(id, tick);
    }
}

void ReplicationServer::set_physics_sleeping(NetId id, bool sleeping, u32 tick) {
    set_dormant(id, sleeping, tick);
}

void ReplicationServer::set_gameplay_active(NetId id, bool active, u32 tick) {
    set_dormant(id, !active, tick);
}

DormancyState ReplicationServer::dormancy_state(NetId id) const {
    return dormancy_.state(id);
}

std::vector<std::vector<u8>> ReplicationServer::build_wake_messages(u32 client_id, u32 tick) {
    (void)tick;
    const std::vector<NetId> pending = dormancy_.pending_wakes(client_id);
    std::vector<std::vector<u8>> messages;
    constexpr usize kBatch = 32;
    for (usize begin = 0; begin < pending.size(); begin += kBatch) {
        const usize end = std::min(begin + kBatch, pending.size());
        messages.push_back(encode_wake_batch(std::span<const NetId>(pending.data() + begin, end - begin)));
    }
    return messages;
}

void ReplicationServer::acknowledge_wake(u32 client_id, NetId id) {
    dormancy_.acknowledge_wake(client_id, id);
}

bool ReplicationServer::client_knows(u32 client_id, NetId id) const {
    const auto entry = clients_.find(client_id);
    return entry != clients_.end() && entry->second.known.contains(id);
}

std::vector<NetId> ReplicationServer::relevant_entities(u32 client_id) const {
    const auto entry = clients_.find(client_id);
    if (entry == clients_.end()) {
        return {};
    }
    return gather_relevant(entry->second);
}

std::vector<NetId> ReplicationServer::last_sent_ids(u32 client_id) const {
    const auto entry = clients_.find(client_id);
    return entry == clients_.end() ? std::vector<NetId>{} : entry->second.last_sent_ids;
}

u32 ReplicationServer::last_sent_record_count(u32 client_id) const {
    const auto entry = clients_.find(client_id);
    return entry == clients_.end() ? 0u : entry->second.last_record_count;
}

u32 ReplicationServer::bytes_sent_this_tick(u32 client_id) const {
    const auto entry = clients_.find(client_id);
    return entry == clients_.end() ? 0u : entry->second.bytes_this_tick;
}

u64 ReplicationServer::bytes_sent_total(u32 client_id) const {
    const auto entry = clients_.find(client_id);
    return entry == clients_.end() ? 0u : entry->second.bytes_total;
}

void ReplicationServer::acknowledge(u32 client_id, u32 tick) {
    const auto entry = clients_.find(client_id);
    if (entry == clients_.end()) {
        return;
    }
    ClientState& client = entry->second;
    if (client.acked_tick != 0xFFFFFFFFu && tick <= client.acked_tick) {
        return;
    }
    const u32 slot = tick % kBaselineRingSize;
    if (client.ring_tick[slot] != tick) {
        return;
    }
    client.acked_tick = tick;
    for (auto entry = client.full_sent_tick.begin(); entry != client.full_sent_tick.end();) {
        if (tick >= entry->second) {
            (void)dormancy_.take_full_delta(client_id, entry->first);
            entry = client.full_sent_tick.erase(entry);
        } else {
            ++entry;
        }
    }
    recompute_dirty(client);
}

ReplicationClient::ReplicationClient(u32 schema_hash) : schema_hash_(schema_hash) {}

void ReplicationClient::reset() {
    entities_.clear();
    pending_.clear();
    last_applied_tick_ = 0xFFFFFFFFu;
    snapshots_applied_ = 0;
    snapshots_rejected_ = 0;
    unknown_entities_ = 0;
    bytes_applied_ = 0;
    stale_rejections_ = 0;
}

bool ReplicationClient::receive_snapshot(std::span<const u8> payload, u32& ack_tick) {
    BitReader reader(payload);
    u8 type = 0;
    u32 tick = 0;
    u32 baseline_tick = 0;
    u32 schema_hash = 0;
    u16 chunk_index = 0;
    u16 chunk_count = 0;
    u16 record_count = 0;
    if (!reader.read_u8(type) || type != static_cast<u8>(NetMessageType::Snapshot) ||
        !reader.read_u32(tick) || !reader.read_u32(baseline_tick) || !reader.read_u32(schema_hash) ||
        !reader.read_u16(chunk_index) || !reader.read_u16(chunk_count) || !reader.read_u16(record_count) ||
        !reader.ok() || schema_hash != schema_hash_ || chunk_count == 0u ||
        chunk_count > kMaxSnapshotChunks || chunk_index >= chunk_count) {
        ++snapshots_rejected_;
        return false;
    }

    // Returns true when the caller should adopt this packet as a fresh baseline.
    const auto should_resync = [&]() {
        ++snapshots_rejected_;
        // Count one rejection per snapshot: only the first chunk of a multi-chunk
        // snapshot advances the resync window. A retransmitted snapshot also starts
        // at chunk zero, so identical ticks still count while their chunks do not.
        if (chunk_index == 0u) {
            ++stale_rejections_;
        }
        if (stale_rejections_ < kResyncRejections) {
            return false;
        }
        // The server may have restarted or reset its tick. Adopting its next
        // snapshot as a fresh baseline is only correct if the old entity set is
        // dropped too; otherwise every entity the new world does not respawn
        // survives as a ghost.
        entities_.clear();
        unknown_entities_ = 0;
        last_applied_tick_ = 0xFFFFFFFFu;
        pending_.clear();
        stale_rejections_ = 0;
        return true;
    };

    if (last_applied_tick_ != 0xFFFFFFFFu && tick <= last_applied_tick_) {
        if (!should_resync()) {
            return false;
        }
    }
    // A fresh client must accept its first snapshot whatever the server tick is: a
    // session that has been running for more than 256 ticks would otherwise never
    // receive a baseline. After the first apply, bound how far ahead a peer can push
    // the applied tick so a bad packet cannot pin pending state indefinitely.
    if (last_applied_tick_ != 0xFFFFFFFFu) {
        const u64 future_limit = static_cast<u64>(last_applied_tick_) + 256ull;
        if (static_cast<u64>(tick) > future_limit && !should_resync()) {
            return false;
        }
    }
    if (!pending_.contains(tick)) {
        if (pending_.size() >= kMaxPendingSnapshots) {
            ++snapshots_rejected_;
            return false;
        }
        usize announced_chunks = chunk_count;
        for (const auto& [pending_tick, snapshot] : pending_) {
            (void)pending_tick;
            announced_chunks += std::max<usize>(1, snapshot.chunk_count);
        }
        if (announced_chunks > kMaxPendingSnapshotChunkUnits) {
            ++snapshots_rejected_;
            return false;
        }
    }

    PendingSnapshot& pending = pending_[tick];
    if (pending.chunk_count == 0u) {
        pending.chunk_count = chunk_count;
        pending.baseline_tick = baseline_tick;
        pending.received.assign(chunk_count, 0u);
        pending.chunks.resize(chunk_count);
    } else if (pending.chunk_count != chunk_count || pending.baseline_tick != baseline_tick) {
        pending = PendingSnapshot{};
        pending.chunk_count = chunk_count;
        pending.baseline_tick = baseline_tick;
        pending.received.assign(chunk_count, 0u);
        pending.chunks.resize(chunk_count);
    }

    if (pending.received[chunk_index] != 0u) {
        return false;
    }
    pending.chunks[chunk_index].assign(payload.begin(), payload.end());
    pending.received[chunk_index] = 1u;

    for (const u8 received : pending.received) {
        if (received == 0u) {
            return false;
        }
    }

    bool applied = true;
    // A multi-chunk snapshot must never leave half its records applied. Record
    // only the records we touch instead of copying the whole entity map: a
    // failed chunk is rolled back from the per-record log below.
    undo_log_.clear();
    const u64 previous_unknown = unknown_entities_;
    for (u16 index = 0; index < pending.chunk_count; ++index) {
        if (!apply_chunk(std::span<const u8>(pending.chunks[index].data(), pending.chunks[index].size()),
                         tick)) {
            applied = false;
            break;
        }
    }

    if (!applied) {
        revert_snapshot();
        unknown_entities_ = previous_unknown;
        pending_.erase(tick);
        ++snapshots_rejected_;
        return false;
    }

    last_applied_tick_ = tick;
    stale_rejections_ = 0;
    ++snapshots_applied_;
    bytes_applied_ += payload.size();
    ack_tick = tick;
    for (auto entry = pending_.begin(); entry != pending_.end();) {
        if (entry->first <= tick) {
            entry = pending_.erase(entry);
        } else {
            ++entry;
        }
    }
    return true;
}

void ReplicationClient::record_undo(NetId id) {
    const auto existing = entities_.find(id);
    EntityUndo entry;
    entry.id = id;
    if (existing != entities_.end()) {
        entry.existed = true;
        entry.previous = existing->second;
    }
    undo_log_.push_back(entry);
}

void ReplicationClient::revert_snapshot() {
    for (auto entry = undo_log_.rbegin(); entry != undo_log_.rend(); ++entry) {
        if (entry->existed) {
            entities_.insert_or_assign(entry->id, entry->previous);
        } else {
            entities_.erase(entry->id);
        }
    }
    undo_log_.clear();
}

bool ReplicationClient::apply_chunk(std::span<const u8> chunk, u32 expected_tick) {
    BitReader reader(chunk);
    u8 type = 0;
    u32 tick = 0;
    u32 baseline_tick = 0;
    u32 schema_hash = 0;
    u16 chunk_index = 0;
    u16 chunk_count = 0;
    u16 record_count = 0;
    if (!reader.read_u8(type) || type != static_cast<u8>(NetMessageType::Snapshot) ||
        !reader.read_u32(tick) || !reader.read_u32(baseline_tick) || !reader.read_u32(schema_hash) ||
        !reader.read_u16(chunk_index) || !reader.read_u16(chunk_count) || !reader.read_u16(record_count)) {
        return false;
    }
    (void)baseline_tick;
    (void)chunk_index;
    (void)chunk_count;
    if (tick != expected_tick || schema_hash != schema_hash_) {
        return false;
    }

    u32 previous_packed = 0;
    for (u16 index = 0; index < record_count; ++index) {
        u8 kind = 0;
        u32 delta = 0;
        if (!reader.read_u8(kind) || !reader.read_varint(delta)) {
            return false;
        }
        const u32 packed = previous_packed + delta;
        previous_packed = packed;
        const NetId id = unpack_net_id(packed);
        if (!id.valid()) {
            return false;
        }

        if (kind == kRecordSpawn) {
            u32 archetype = 0;
            u32 owner = 0;
            if (!reader.read_u32(archetype) || !reader.read_u32(owner)) {
                return false;
            }
            detail::QuantizedEntity quantized;
            if (!read_fields(reader, quantized, kAllEntityDeltaFields)) {
                return false;
            }
            record_undo(id);
            ReplicatedEntity entity;
            entity.id = id;
            entity.state = state_from_quantized(quantized);
            entity.state.archetype = archetype;
            entity.state.owner = owner;
            entities_.insert_or_assign(id, entity);
        } else if (kind == kRecordUpdate) {
            u8 mask = 0;
            if (!reader.read_u8(mask)) {
                return false;
            }
            if ((mask & kAllEntityDeltaFields) != mask) {
                return false;
            }
            record_undo(id);
            ReplicatedEntity updated;
            const auto existing = entities_.find(id);
            if (existing != entities_.end()) {
                updated = existing->second;
            } else {
                updated.id = id;
            }
            detail::QuantizedEntity current = quantize_state(updated.state);
            if (!read_fields(reader, current, mask)) {
                return false;
            }
            updated.id = id;
            NetEntityState next = state_from_quantized(current);
            next.archetype = updated.state.archetype;
            next.owner = updated.state.owner;
            updated.state = next;
            if (existing != entities_.end()) {
                existing->second = updated;
            } else {
                ++unknown_entities_;
            }
        } else if (kind == kRecordDespawn) {
            record_undo(id);
            entities_.erase(id);
        } else {
            return false;
        }
    }

    return reader.ok() && reader.at_end();
}

const NetEntityState* ReplicationClient::find(NetId id) const {
    const auto entry = entities_.find(id);
    return entry == entities_.end() ? nullptr : &entry->second.state;
}

const ReplicatedEntity* ReplicationClient::find_replicated(NetId id) const {
    const auto entry = entities_.find(id);
    return entry == entities_.end() ? nullptr : &entry->second;
}

std::vector<ReplicatedEntity> ReplicationClient::entities() const {
    std::vector<ReplicatedEntity> result;
    result.reserve(entities_.size());
    for (const auto& [id, entity] : entities_) {
        (void)id;
        result.push_back(entity);
    }
    return result;
}

std::vector<u8> encode_snapshot_ack(u32 tick) {
    BitWriter writer;
    writer.write_u8(static_cast<u8>(NetMessageType::SnapshotAck));
    writer.write_u32(tick);
    return writer.take();
}

bool decode_snapshot_ack(std::span<const u8> payload, u32& tick) {
    BitReader reader(payload);
    u8 type = 0;
    if (!reader.read_u8(type) || type != static_cast<u8>(NetMessageType::SnapshotAck) ||
        !reader.read_u32(tick)) {
        return false;
    }
    return reader.ok() && reader.at_end();
}

std::vector<u8> encode_resync_request(u32 last_applied_tick) {
    BitWriter writer;
    writer.write_u8(static_cast<u8>(NetMessageType::ResyncRequest));
    writer.write_u32(last_applied_tick);
    return writer.take();
}

bool decode_resync_request(std::span<const u8> payload, u32& last_applied_tick) {
    BitReader reader(payload);
    u8 type = 0;
    if (!reader.read_u8(type) || type != static_cast<u8>(NetMessageType::ResyncRequest) ||
        !reader.read_u32(last_applied_tick)) {
        return false;
    }
    return reader.ok() && reader.at_end();
}

} // namespace whale::net
