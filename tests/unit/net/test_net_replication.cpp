#include "test_framework.h"
#include "whale/net/NetReplication.h"

#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <span>
#include <thread>
#include <vector>

namespace {

using namespace whale;
using namespace whale::net;

constexpr u32 kSchema = 0x51525354u;

NetEntityState make_state(f32 x, f32 y, f32 z, u32 archetype, u32 owner) {
    NetEntityState state;
    state.position = Vec3(x, y, z);
    state.rotation = Quat::from_euler(0.1f, 0.7f, -0.2f);
    state.archetype = archetype;
    state.owner = owner;
    return state;
}

bool apply_chunks(ReplicationClient& client, const std::vector<std::vector<u8>>& chunks, u32& applied_tick) {
    bool applied = false;
    for (const std::vector<u8>& chunk : chunks) {
        u32 tick = 0;
        if (client.receive_snapshot(std::span<const u8>(chunk.data(), chunk.size()), tick)) {
            applied_tick = tick;
            applied = true;
        }
    }
    return applied;
}

usize chunk_bytes(const std::vector<std::vector<u8>>& chunks) {
    usize total = 0;
    for (const std::vector<u8>& chunk : chunks) {
        total += chunk.size();
    }
    return total;
}

std::vector<u8> flatten_chunks(const std::vector<std::vector<u8>>& chunks) {
    std::vector<u8> bytes;
    for (const std::vector<u8>& chunk : chunks) {
        bytes.insert(bytes.end(), chunk.begin(), chunk.end());
    }
    return bytes;
}

// RAII guard for the process-wide packed-collect switch and its diagnostic
// counters: the gate is restored on scope exit even if a check fails early.
struct PackedGateGuard {
    explicit PackedGateGuard(bool enabled) : previous_(NetDirtySlots::packed_collect_enabled()) {
        NetDirtySlots::set_packed_collect_enabled(enabled);
        NetDirtySlots::reset_packed_collect_counters();
    }
    ~PackedGateGuard() { NetDirtySlots::set_packed_collect_enabled(previous_); }
    PackedGateGuard(const PackedGateGuard&) = delete;
    PackedGateGuard& operator=(const PackedGateGuard&) = delete;

    bool previous_;
};

// Caller-owned fixed storage. No heap is used by collect_into itself.
struct PackedStorage {
    static constexpr usize kCapacity = 16u;
    std::array<NetDirtySlots::CollectedMark, kCapacity> marks{};
    std::array<NetDirtySlots::Cell*, kCapacity> cells{};
    std::array<NetDirtySlots::PackedBucket, kCapacity> buckets{};
    NetDirtySlots::PackedBatch batch{
        std::span<NetDirtySlots::CollectedMark>(marks.data(), marks.size()),
        std::span<NetDirtySlots::Cell*>(cells.data(), cells.size()),
        std::span<NetDirtySlots::PackedBucket>(buckets.data(), buckets.size())};
};

} // namespace

TEST_CASE(net_replication_spawn_update_despawn) {
    ReplicationServer server(kSchema);
    ReplicationClient client(kSchema);
    server.add_client(1u);

    const NetId first = server.spawn(make_state(1.0f, 2.0f, 3.0f, 10u, 1u));
    const NetId second = server.spawn(make_state(-4.0f, 0.5f, 7.0f, 20u, 2u));
    const NetId third = server.spawn(make_state(0.25f, -0.75f, 1.5f, 30u, 1u));
    REQUIRE(first.valid());
    REQUIRE(second.valid());
    REQUIRE(third.valid());

    u32 ack_tick = 0;
    const auto spawn_chunks = server.build_snapshot(1u, 0u);
    REQUIRE(apply_chunks(client, spawn_chunks, ack_tick));
    CHECK(ack_tick == 0u);
    CHECK(client.entity_count() == 3u);
    server.acknowledge(1u, ack_tick);

    const NetEntityState* first_state = client.find(first);
    REQUIRE(first_state != nullptr);
    CHECK_NEAR(first_state->position.x, 1.0f, 0.002f);
    CHECK_NEAR(first_state->position.y, 2.0f, 0.002f);
    CHECK_NEAR(first_state->position.z, 3.0f, 0.002f);
    CHECK(first_state->archetype == 10u);
    CHECK(first_state->owner == 1u);

    NetEntityState updated = make_state(-3.75f, 0.5f, 7.0f, 20u, 2u);
    updated.user_state = 99u;
    REQUIRE(server.update(second, updated));
    const auto update_chunks = server.build_snapshot(1u, 1u);
    REQUIRE(!update_chunks.empty());
    REQUIRE(apply_chunks(client, update_chunks, ack_tick));
    CHECK(ack_tick == 1u);
    server.acknowledge(1u, ack_tick);

    const NetEntityState* second_state = client.find(second);
    REQUIRE(second_state != nullptr);
    CHECK_NEAR(second_state->position.x, -3.75f, 0.002f);
    CHECK(second_state->user_state == 99u);
    const NetEntityState* unchanged = client.find(first);
    REQUIRE(unchanged != nullptr);
    CHECK_NEAR(unchanged->position.x, 1.0f, 0.002f);

    REQUIRE(server.despawn(first));
    const auto despawn_chunks = server.build_snapshot(1u, 2u);
    REQUIRE(apply_chunks(client, despawn_chunks, ack_tick));
    server.acknowledge(1u, ack_tick);
    CHECK(client.entity_count() == 2u);
    CHECK(client.find(first) == nullptr);
    REQUIRE(client.find(second) != nullptr);

    const NetId fourth = server.spawn(make_state(9.0f, 9.0f, 9.0f, 40u, 2u));
    const auto respawn_chunks = server.build_snapshot(1u, 3u);
    REQUIRE(apply_chunks(client, respawn_chunks, ack_tick));
    server.acknowledge(1u, ack_tick);
    CHECK(client.entity_count() == 3u);
    CHECK(client.find(fourth) != nullptr);

    CHECK(client.snapshots_rejected() == 0u);
    CHECK(client.unknown_entities() == 0u);
    CHECK(server.baseline_entity_count(1u, 0u) == 3u);
}

TEST_CASE(net_replication_delta_encodes_velocity_health_and_state) {
    ReplicationServer server(kSchema);
    ReplicationClient client(kSchema);
    server.add_client(1u);

    NetEntityState full = make_state(1.0f, 2.0f, 3.0f, 10u, 1u);
    full.velocity = Vec3(1.25f, -2.5f, 3.75f);
    full.health = 0.5f;
    full.state = 7u;
    full.user_state = 0xABCDEF01u;
    const NetId id = server.spawn(full);

    u32 ack_tick = 0;
    REQUIRE(apply_chunks(client, server.build_snapshot(1u, 0u), ack_tick));
    server.acknowledge(1u, ack_tick);
    const NetEntityState* spawned = client.find(id);
    REQUIRE(spawned != nullptr);
    CHECK_NEAR(spawned->velocity.x, 1.25f, 0.004f);
    CHECK_NEAR(spawned->velocity.y, -2.5f, 0.004f);
    CHECK_NEAR(spawned->velocity.z, 3.75f, 0.004f);
    CHECK_NEAR(spawned->health, 0.5f, 1.0e-4f);
    CHECK(spawned->state == 7u);
    CHECK(spawned->user_state == 0xABCDEF01u);

 // A velocity-only change must encode exactly the six velocity bytes behind
 // the mask; other fields stay at the client's previous values.
    NetEntityState moved = full;
    moved.velocity = Vec3(-4.5f, 0.25f, 0.0f);
    REQUIRE(server.update(id, moved));
    const auto velocity_chunks = server.build_snapshot(1u, 1u);
    const usize velocity_bytes = chunk_bytes(velocity_chunks);
    REQUIRE(apply_chunks(client, velocity_chunks, ack_tick));
    server.acknowledge(1u, ack_tick);
    const NetEntityState* after_velocity = client.find(id);
    REQUIRE(after_velocity != nullptr);
    CHECK_NEAR(after_velocity->velocity.x, -4.5f, 0.004f);
    CHECK_NEAR(after_velocity->position.x, 1.0f, 0.002f);
 // 19 header + kind + id varint + mask + 6 bytes is 28; allow the id varint
 // to grow for later test-only NetIds.
    CHECK(velocity_bytes <= 32u);

    NetEntityState hurt = moved;
    hurt.health = 0.125f;
    hurt.state = 9u;
    hurt.user_state = 0x11223344u;
    REQUIRE(server.update(id, hurt));
    REQUIRE(apply_chunks(client, server.build_snapshot(1u, 2u), ack_tick));
    server.acknowledge(1u, ack_tick);
    const NetEntityState* after_hurt = client.find(id);
    REQUIRE(after_hurt != nullptr);
    CHECK_NEAR(after_hurt->health, 0.125f, 1.0e-4f);
    CHECK(after_hurt->state == 9u);
    CHECK(after_hurt->user_state == 0x11223344u);
    CHECK_NEAR(after_hurt->velocity.x, -4.5f, 0.004f);
}

TEST_CASE(net_replication_delta_against_acked_baseline_self_heals) {
    ReplicationServer server(kSchema);
    ReplicationClient client(kSchema);
    server.add_client(1u);

    const NetId entity = server.spawn(make_state(0.0f, 0.0f, 0.0f, 1u, 1u));
    u32 ack_tick = 0;
    REQUIRE(apply_chunks(client, server.build_snapshot(1u, 0u), ack_tick));
    server.acknowledge(1u, ack_tick);
    REQUIRE(ack_tick == 0u);
    CHECK(server.acked_tick(1u) == 0u);

 // Tick 1 is lost entirely. Tick 2 must still diff against the acked tick 0.
    REQUIRE(server.update(entity, make_state(1.0f, 0.0f, 0.0f, 1u, 1u)));
    const auto lost_chunks = server.build_snapshot(1u, 1u);
    CHECK(!lost_chunks.empty());

    REQUIRE(server.update(entity, make_state(2.0f, 0.0f, 0.0f, 1u, 1u)));
    const auto recovered_chunks = server.build_snapshot(1u, 2u);
    REQUIRE(apply_chunks(client, recovered_chunks, ack_tick));
    server.acknowledge(1u, ack_tick);
    CHECK(ack_tick == 2u);

    const NetEntityState* recovered = client.find(entity);
    REQUIRE(recovered != nullptr);
    CHECK_NEAR(recovered->position.x, 2.0f, 0.002f);

 // A second lost snapshot must not leave a permanent hole.
    REQUIRE(server.update(entity, make_state(3.0f, 0.0f, 0.0f, 1u, 1u)));
    const auto second_lost = server.build_snapshot(1u, 3u);
    CHECK(!second_lost.empty());
    REQUIRE(server.update(entity, make_state(4.0f, 0.0f, 0.0f, 1u, 1u)));
    const auto second_recovered = server.build_snapshot(1u, 4u);
    REQUIRE(apply_chunks(client, second_recovered, ack_tick));
    server.acknowledge(1u, ack_tick);

    const NetEntityState* final_state = client.find(entity);
    REQUIRE(final_state != nullptr);
    CHECK_NEAR(final_state->position.x, 4.0f, 0.002f);
    CHECK(client.last_applied_tick() == 4u);
    CHECK(server.acked_tick(1u) == 4u);
}

TEST_CASE(net_replication_per_client_pvs) {
    ReplicationServer server(kSchema);
    server.add_client(1u);
    server.add_client(2u);
    const NetId near = server.spawn(make_state(20.0f, 0.0f, 0.0f, 1u, 1u));
    const NetId far = server.spawn(make_state(90.0f, 0.0f, 0.0f, 2u, 1u));

 // No viewpoint: distance culling is off, so PVS is the only filter here.
    server.set_client_pvs(1u, [near](NetId id) { return id == near; });
    server.set_client_pvs(2u, [](NetId) { return true; });
    CHECK(server.has_client_pvs(1u));
    CHECK(server.has_client_pvs(2u));

    ReplicationClient client_a(kSchema);
    ReplicationClient client_b(kSchema);
    u32 ack_a = 0;
    u32 ack_b = 0;
    REQUIRE(apply_chunks(client_a, server.build_snapshot(1u, 0u), ack_a));
    REQUIRE(apply_chunks(client_b, server.build_snapshot(2u, 0u), ack_b));
    CHECK(client_a.find(near) != nullptr);
    CHECK(client_a.find(far) == nullptr);
    CHECK(client_b.find(near) != nullptr);
    CHECK(client_b.find(far) != nullptr);

 // Clearing the PVS restores the unfiltered behavior for that client only.
    server.set_client_pvs(1u, {});
    CHECK(!server.has_client_pvs(1u));
    REQUIRE(apply_chunks(client_a, server.build_snapshot(1u, 1u), ack_a));
    CHECK(client_a.find(far) != nullptr);
}

TEST_CASE(net_replication_per_client_interest_scale) {
    ReplicationServer server(kSchema);
    server.add_client(1u);
    server.add_client(2u);

    InterestSettings interest;
    interest.radius = 50.0f;
    interest.leave_radius = 50.0f;
    server.configure_interest(interest);
    server.set_client_viewpoint(1u, Vec3{0.0f, 0.0f, 0.0f});
    server.set_client_viewpoint(2u, Vec3{0.0f, 0.0f, 0.0f});
    REQUIRE(server.set_client_interest_scale(1u, 1.0f));
    REQUIRE(server.set_client_interest_scale(2u, 2.0f));
    CHECK_NEAR(server.client_interest_scale(2u), 2.0, 1.0e-9);
    CHECK(!server.set_client_interest_scale(99u, 2.0f));
    CHECK(!server.set_client_interest_scale(1u, std::numeric_limits<f32>::quiet_NaN()));
    CHECK_NEAR(server.client_interest_scale(1u), 1.0, 1.0e-9); // rejected, unchanged

    const NetId near = server.spawn(make_state(20.0f, 0.0f, 0.0f, 1u, 1u));
    const NetId far = server.spawn(make_state(90.0f, 0.0f, 0.0f, 2u, 1u));

    ReplicationClient client_a(kSchema);
    ReplicationClient client_b(kSchema);
    u32 ack_a = 0;
    u32 ack_b = 0;
    REQUIRE(apply_chunks(client_a, server.build_snapshot(1u, 0u), ack_a));
    REQUIRE(apply_chunks(client_b, server.build_snapshot(2u, 0u), ack_b));

    CHECK(client_a.find(near) != nullptr);
    CHECK(client_a.find(far) == nullptr); // 90 m outside the 50 m radius
    CHECK(client_b.find(near) != nullptr);
    CHECK(client_b.find(far) != nullptr); // 100 m radius after the per-client scale
}

TEST_CASE(net_replication_per_client_pvs_and_interest_scale_independent) {
    ReplicationServer server(kSchema);
    server.add_client(1u);
    server.add_client(2u);

    InterestSettings interest;
    interest.radius = 50.0f;
    interest.leave_radius = 50.0f;
    server.configure_interest(interest);
    server.set_client_viewpoint(1u, Vec3{0.0f, 0.0f, 0.0f});
    server.set_client_viewpoint(2u, Vec3{0.0f, 0.0f, 0.0f});
    REQUIRE(server.set_client_interest_scale(1u, 1.0f)); // 50 m radius
    REQUIRE(server.set_client_interest_scale(2u, 2.0f)); // 100 m radius

 // One shared world, at increasing distances from both viewpoints.
    const NetId f = server.spawn(make_state(10.0f, 0.0f, 0.0f, 1u, 1u));  // 10 m
    const NetId a = server.spawn(make_state(20.0f, 0.0f, 0.0f, 1u, 1u));  // 20 m
    const NetId e = server.spawn(make_state(40.0f, 0.0f, 0.0f, 1u, 1u));  // 40 m
    const NetId b = server.spawn(make_state(60.0f, 0.0f, 0.0f, 1u, 1u));  // 60 m
    const NetId c = server.spawn(make_state(90.0f, 0.0f, 0.0f, 1u, 1u));  // 90 m

 // Client 1: PVS admits a, but its 50 m scale drops b and c.
 // Client 2: its 100 m scale admits b and c, but its PVS drops f/a/e.
    server.set_client_pvs(1u, [a](NetId id) { return id == a; });
    server.set_client_pvs(2u, [b, c](NetId id) { return id == b || id == c; });

    ReplicationClient client_a(kSchema);
    ReplicationClient client_b(kSchema);
    u32 ack_a = 0;
    u32 ack_b = 0;
    REQUIRE(apply_chunks(client_a, server.build_snapshot(1u, 0u), ack_a));
    REQUIRE(apply_chunks(client_b, server.build_snapshot(2u, 0u), ack_b));
    server.acknowledge(1u, ack_a);
    server.acknowledge(2u, ack_b);

 // Different PVS predicates plus different interest scales yield different sets.
    CHECK(client_a.entity_count() == 1u);
    CHECK(client_a.find(a) != nullptr);
    CHECK(client_a.find(f) == nullptr); // in radius, blocked by PVS
    CHECK(client_a.find(e) == nullptr); // in radius, blocked by PVS
    CHECK(client_a.find(b) == nullptr); // 60 m outside the 50 m scale
    CHECK(client_a.find(c) == nullptr);
    CHECK(client_b.entity_count() == 2u);
    CHECK(client_b.find(b) != nullptr);
    CHECK(client_b.find(c) != nullptr); // 90 m inside the 100 m scale
    CHECK(client_b.find(f) == nullptr); // blocked by client 2's PVS
    CHECK(client_b.find(a) == nullptr);
    CHECK(client_b.find(e) == nullptr);

 // Changing client 1's predicate adds an in-radius entity to client 1 only.
    server.set_client_pvs(1u, [a, e](NetId id) { return id == a || id == e; });
    REQUIRE(apply_chunks(client_a, server.build_snapshot(1u, 1u), ack_a));
    server.acknowledge(1u, ack_a);
    REQUIRE(apply_chunks(client_b, server.build_snapshot(2u, 1u), ack_b));
    server.acknowledge(2u, ack_b);
    CHECK(client_a.entity_count() == 2u);
    CHECK(client_a.find(e) != nullptr);
    CHECK(client_a.find(f) == nullptr);
    CHECK(client_b.entity_count() == 2u);
    CHECK(client_b.find(b) != nullptr);
    CHECK(client_b.find(c) != nullptr);
    CHECK(client_b.find(a) == nullptr);
    CHECK(client_b.find(e) == nullptr);

 // Clearing client 1's predicate affects it alone; client 2 stays filtered.
    server.set_client_pvs(1u, {});
    CHECK(!server.has_client_pvs(1u));
    CHECK(server.has_client_pvs(2u));
    REQUIRE(apply_chunks(client_a, server.build_snapshot(1u, 2u), ack_a));
    server.acknowledge(1u, ack_a);
    REQUIRE(apply_chunks(client_b, server.build_snapshot(2u, 2u), ack_b));
    server.acknowledge(2u, ack_b);
    CHECK(client_a.entity_count() == 3u);
    CHECK(client_a.find(f) != nullptr); // unblocked, still inside 50 m
    CHECK(client_a.find(a) != nullptr);
    CHECK(client_a.find(e) != nullptr);
    CHECK(client_a.find(b) == nullptr); // still outside the 50 m scale
    CHECK(client_b.entity_count() == 2u);
    CHECK(client_b.find(b) != nullptr);
    CHECK(client_b.find(c) != nullptr);
    CHECK(client_b.find(f) == nullptr);
    CHECK(client_b.find(a) == nullptr);
}

TEST_CASE(net_replication_interest_scale_clamps_and_rejects_non_finite) {
    ReplicationServer server(kSchema);
    server.add_client(1u);

    constexpr f32 kMinScale = 0.1f;
    constexpr f32 kMaxScale = 4.0f;
    constexpr f64 kTolerance = 1.0e-6;

 // Out-of-range values are accepted but clamped to the documented [0.1, 4] range.
    REQUIRE(server.set_client_interest_scale(1u, 0.01f));
    CHECK_NEAR(server.client_interest_scale(1u), kMinScale, kTolerance);
    REQUIRE(server.set_client_interest_scale(1u, 100.0f));
    CHECK_NEAR(server.client_interest_scale(1u), kMaxScale, kTolerance);

 // Exact bounds are preserved.
    REQUIRE(server.set_client_interest_scale(1u, kMinScale));
    CHECK_NEAR(server.client_interest_scale(1u), kMinScale, kTolerance);
    REQUIRE(server.set_client_interest_scale(1u, kMaxScale));
    CHECK_NEAR(server.client_interest_scale(1u), kMaxScale, kTolerance);

 // Non-finite input is rejected and leaves the stored scale untouched.
    const f32 before = server.client_interest_scale(1u);
    CHECK(!server.set_client_interest_scale(1u, std::numeric_limits<f32>::quiet_NaN()));
    CHECK_NEAR(server.client_interest_scale(1u), before, kTolerance);
    CHECK(!server.set_client_interest_scale(1u, std::numeric_limits<f32>::infinity()));
    CHECK_NEAR(server.client_interest_scale(1u), before, kTolerance);
    CHECK(!server.set_client_interest_scale(1u, -std::numeric_limits<f32>::infinity()));
    CHECK_NEAR(server.client_interest_scale(1u), before, kTolerance);

 // Unknown clients are rejected; the getter falls back to the neutral 1.0.
    CHECK(!server.set_client_interest_scale(99u, 2.0f));
    CHECK_NEAR(server.client_interest_scale(99u), 1.0, kTolerance);
}

TEST_CASE(net_replication_chunking_and_bandwidth_accounting) {
    ReplicationServer server(kSchema, 120u);
    ReplicationClient client(kSchema);
    server.add_client(7u);

    std::vector<NetId> ids;
    ids.reserve(30);
    for (u32 index = 0; index < 30; ++index) {
        ids.push_back(server.spawn(
            make_state(static_cast<f32>(index) * 1.5f, 0.5f, static_cast<f32>(index) * -0.25f, index, 1u)));
    }

    u32 ack_tick = 0;
    const auto full_chunks = server.build_snapshot(7u, 0u);
    REQUIRE(full_chunks.size() > 1u);
    for (const std::vector<u8>& chunk : full_chunks) {
        CHECK(chunk.size() <= 120u);
    }
    const usize full_bytes = chunk_bytes(full_chunks);
    REQUIRE(apply_chunks(client, full_chunks, ack_tick));
    CHECK(client.entity_count() == 30u);
    server.acknowledge(7u, ack_tick);

    REQUIRE(server.update(ids[5], make_state(5.0f, 1.0f, 5.0f, 5u, 1u)));
    const auto delta_chunks = server.build_snapshot(7u, 1u);
    const usize delta_bytes = chunk_bytes(delta_chunks);
    REQUIRE(apply_chunks(client, delta_chunks, ack_tick));
    CHECK(ack_tick == 1u);
    CHECK(delta_bytes < full_bytes / 4u);
    CHECK(client.bytes_applied() > 0u);

    const NetEntityState* moved = client.find(ids[5]);
    REQUIRE(moved != nullptr);
    CHECK_NEAR(moved->position.x, 5.0f, 0.002f);
    CHECK_NEAR(moved->position.y, 1.0f, 0.002f);
}

TEST_CASE(net_replication_rejects_bad_schema_and_truncated_payload) {
    ReplicationServer server(1u);
    ReplicationClient mismatched(2u);
    server.add_client(1u);
    (void)server.spawn(make_state(1.0f, 1.0f, 1.0f, 1u, 1u));

    const auto chunks = server.build_snapshot(1u, 0u);
    REQUIRE(!chunks.empty());
    u32 tick = 0;
    CHECK(!mismatched.receive_snapshot(std::span<const u8>(chunks[0].data(), chunks[0].size()), tick));
    CHECK(mismatched.snapshots_rejected() == 1u);

    ReplicationClient truncated_client(1u);
    if (chunks[0].size() > 1u) {
        CHECK(!truncated_client.receive_snapshot(std::span<const u8>(chunks[0].data(), chunks[0].size() - 1u),
                                                 tick));
        CHECK(truncated_client.snapshots_rejected() == 1u);
    }

    const std::vector<u8> ack = encode_snapshot_ack(42u);
    u32 ack_tick = 0;
    REQUIRE(decode_snapshot_ack(std::span<const u8>(ack.data(), ack.size()), ack_tick));
    CHECK(ack_tick == 42u);

    const std::vector<u8> resync = encode_resync_request(17u);
    u32 resync_tick = 0;
    REQUIRE(decode_resync_request(std::span<const u8>(resync.data(), resync.size()), resync_tick));
    CHECK(resync_tick == 17u);
}

TEST_CASE(net_replication_failed_chunk_rolls_back_earlier_chunks) {
    ReplicationServer server(kSchema, 120u);
    ReplicationClient client(kSchema);
    server.add_client(7u);

    std::vector<NetId> ids;
    for (u32 index = 0; index < 30u; ++index) {
        ids.push_back(server.spawn(make_state(static_cast<f32>(index), 0.5f, 0.25f, index, 1u)));
    }
    const auto chunks = server.build_snapshot(7u, 0u);
    REQUIRE(chunks.size() > 1u);

    u32 tick = 0;
    for (usize index = 0; index + 1 < chunks.size(); ++index) {
        CHECK(
            !client.receive_snapshot(std::span<const u8>(chunks[index].data(), chunks[index].size()), tick));
    }
 // The final chunk carries a valid header and records but is truncated at the
 // end, so apply fails after earlier chunks have already mutated the map.
    const std::vector<u8>& last = chunks.back();
    REQUIRE(last.size() > 16u);
    CHECK(!client.receive_snapshot(std::span<const u8>(last.data(), last.size() - 1u), tick));

 // No partial snapshot may survive: every spawn from every chunk was undone.
    CHECK(client.entity_count() == 0u);
    CHECK(client.snapshots_rejected() == 1u);
    CHECK(client.last_applied_tick() == 0xFFFFFFFFu);
}

TEST_CASE(net_replication_owner_and_archetype_changes_replicate) {
    ReplicationServer server(kSchema);
    ReplicationClient client(kSchema);
    server.add_client(1u);

    NetEntityState state = make_state(1.0f, 2.0f, 3.0f, 10u, 1u);
    const NetId id = server.spawn(state);
    u32 ack = 0;
    REQUIRE(apply_chunks(client, server.build_snapshot(1u, 0u), ack));
    server.acknowledge(1u, ack);
    const NetEntityState* found = client.find(id);
    REQUIRE(found != nullptr);
    CHECK(found->archetype == 10u);
    CHECK(found->owner == 1u);

 // An update record cannot carry identity fields. Changing either must force a
 // spawn record, otherwise the client keeps the old owner/archetype forever.
    state.archetype = 20u;
    state.owner = 2u;
    REQUIRE(server.update(id, state));
    REQUIRE(apply_chunks(client, server.build_snapshot(1u, 1u), ack));
    server.acknowledge(1u, ack);
    found = client.find(id);
    REQUIRE(found != nullptr);
    CHECK(found->archetype == 20u);
    CHECK(found->owner == 2u);
}

TEST_CASE(net_replication_accepts_late_join_first_snapshot) {
    ReplicationServer server(kSchema);
    ReplicationClient client(kSchema);
    server.add_client(1u);
    const NetId id = server.spawn(make_state(1.0f, 2.0f, 3.0f, 10u, 1u));

 // A session that has been running for more than 256 ticks must still hand a
 // baseline to a fresh client; only later snapshots are windowed.
    u32 ack = 0;
    REQUIRE(apply_chunks(client, server.build_snapshot(1u, 10'000u), ack));
    CHECK(ack == 10'000u);
    CHECK(client.find(id) != nullptr);

 // A snapshot older than the applied tick is still rejected.
    for (const std::vector<u8>& chunk : server.build_snapshot(1u, 9'999u)) {
        u32 tick = 0;
        CHECK(!client.receive_snapshot(std::span<const u8>(chunk.data(), chunk.size()), tick));
    }
    CHECK(client.snapshots_rejected() > 0u);

 // And the next tick within the window applies.
    REQUIRE(apply_chunks(client, server.build_snapshot(1u, 10'001u), ack));
    CHECK(ack == 10'001u);
}

TEST_CASE(net_replication_recovers_after_a_wedged_applied_tick) {
    ReplicationServer server(kSchema);
    ReplicationClient client(kSchema);
    server.add_client(1u);
    const NetId id = server.spawn(make_state(1.0f, 2.0f, 3.0f, 10u, 1u));

    u32 ack = 0;
 // A first packet with a near-maximum tick pins the client behind every real tick.
    for (const std::vector<u8>& chunk : server.build_snapshot(1u, 0xFFFFFFFEu)) {
        (void)client.receive_snapshot(std::span<const u8>(chunk.data(), chunk.size()), ack);
    }
    REQUIRE(client.last_applied_tick() == 0xFFFFFFFEu);

 // Real ticks are stale. After the bounded resync window the current one must be
 // adopted as a fresh baseline instead of leaving the client wedged forever.
    const auto stale_snapshot = server.build_snapshot(1u, 1u);
    for (u32 attempt = 0; attempt < 140u && client.last_applied_tick() != 1u; ++attempt) {
        for (const std::vector<u8>& chunk : stale_snapshot) {
            (void)client.receive_snapshot(std::span<const u8>(chunk.data(), chunk.size()), ack);
        }
    }
    CHECK(client.last_applied_tick() == 1u);
    CHECK(client.find(id) != nullptr);
}

TEST_CASE(net_replication_resync_clears_entities_after_a_server_restart) {
    ReplicationClient client(kSchema);

 // First session: one entity and a high applied tick.
    ReplicationServer first_server(kSchema);
    first_server.add_client(1u);
    const NetId stale = first_server.spawn(make_state(1.0f, 2.0f, 3.0f, 10u, 1u));
    u32 ack = 0;
    REQUIRE(apply_chunks(client, first_server.build_snapshot(1u, 5'000u), ack));
    REQUIRE(client.find(stale) != nullptr);
    REQUIRE(client.last_applied_tick() == 5'000u);

 // Restart: a new server with its tick reset to zero and a different entity.
    ReplicationServer restarted(kSchema);
    restarted.add_client(1u);
 // Burn slot 1 so the fresh entity has a different NetId than the old one;
 // otherwise the test cannot distinguish a ghost from a valid respawn.
    REQUIRE(restarted.despawn(restarted.spawn(make_state(0.0f, 0.0f, 0.0f, 1u, 1u))));
    const NetId fresh = restarted.spawn(make_state(9.0f, 8.0f, 7.0f, 20u, 2u));
    const auto restarted_chunks = restarted.build_snapshot(1u, 0u);

 // Tick 0 is stale for a while, then the bounded resync adopts it. The old
 // entity must not survive the baseline swap.
    for (u32 attempt = 0; attempt < 160u && client.last_applied_tick() != 0u; ++attempt) {
        for (const std::vector<u8>& chunk : restarted_chunks) {
            (void)client.receive_snapshot(std::span<const u8>(chunk.data(), chunk.size()), ack);
        }
    }
    CHECK(client.last_applied_tick() == 0u);
    CHECK(client.entity_count() == 1u);
    CHECK(client.find(stale) == nullptr);
    REQUIRE(client.find(fresh) != nullptr);
    CHECK_NEAR(client.find(fresh)->position.x, 9.0f, 0.002f);
}

TEST_CASE(net_replication_resync_counts_snapshots_not_chunks) {
    ReplicationServer server(kSchema, 147);
    ReplicationClient client(kSchema);
    server.add_client(1u);
    for (u32 index = 0; index < 16u; ++index) {
        (void)server.spawn(make_state(static_cast<f32>(index), 0.0f, 0.0f, 10u, 1u));
    }

    u32 ack = 0;
    const auto pinned = server.build_snapshot(1u, 0xFFFFFFFEu);
    REQUIRE(pinned.size() >= 2u);
    for (const std::vector<u8>& chunk : pinned) {
        (void)client.receive_snapshot(std::span<const u8>(chunk.data(), chunk.size()), ack);
    }
    REQUIRE(client.last_applied_tick() == 0xFFFFFFFEu);

    const auto stale = server.build_snapshot(1u, 1u);
    REQUIRE(stale.size() >= 2u);
    for (u32 iteration = 0; iteration < 60u; ++iteration) {
        for (const std::vector<u8>& chunk : stale) {
            (void)client.receive_snapshot(std::span<const u8>(chunk.data(), chunk.size()), ack);
        }
    }
 // 60 multi-chunk snapshots must count as 60 rejections, not 60 * chunks.
    CHECK(client.last_applied_tick() == 0xFFFFFFFEu);
    CHECK(client.stale_rejections() == 60u);

    for (u32 iteration = 0; iteration < 60u; ++iteration) {
        for (const std::vector<u8>& chunk : stale) {
            (void)client.receive_snapshot(std::span<const u8>(chunk.data(), chunk.size()), ack);
        }
    }
    CHECK(client.last_applied_tick() == 1u);
}

// ---- opt-in slot dirty tracker -----------------------------
// tests exercise the generation-safe per-client collect
// subset only (no the reference mailbox/inbox hierarchy, transaction replay or push model).

TEST_CASE(net_replication_dirty_slots_one_shot_collect) {
    ReplicationServer server(kSchema);
    server.set_slot_dirty_tracking(true);
    CHECK(server.slot_dirty_tracking());
    server.add_client(1u);

    const NetId id = server.spawn(make_state(1.0f, 2.0f, 3.0f, 10u, 1u));
 // Spawn binds a slot but does not post a mark (spawn already enters dirty_).
    CHECK(server.collected_marks() == 0u);
    server.mark_dirty(id);

    (void)server.build_snapshot(1u, 0u);
    CHECK(server.collected_marks() == 1u);
 // A second collect with no new marks yields nothing.
    (void)server.build_snapshot(1u, 1u);
    CHECK(server.collected_marks() == 1u);
    CHECK(server.stale_mark_rejections() == 0u);
    CHECK(server.locked_mark_rejections() == 0u);
    CHECK(server.lost_marks() == 0u);

 // Opt-in is additive: a default-off server posts and collects nothing.
    ReplicationServer legacy(kSchema);
    CHECK(!legacy.slot_dirty_tracking());
    legacy.add_client(1u);
    const NetId legacy_id = legacy.spawn(make_state(1.0f, 2.0f, 3.0f, 10u, 1u));
    legacy.mark_dirty(legacy_id);
    (void)legacy.build_snapshot(1u, 0u);
    CHECK(legacy.collected_marks() == 0u);
    CHECK(legacy.stale_mark_rejections() == 0u);
}

TEST_CASE(net_replication_dirty_slots_generation_safety) {
    NetDirtySlots tracker;
    tracker.add_subscriber(1u);

    const NetId old{7u, 1u};
    REQUIRE(tracker.assign_slot(old));
    REQUIRE(tracker.mark(old, 0x1u));
    CHECK(tracker.collect(1u).size() == 1u);

 // Reuse the slot index with a new generation. Marks naming the old id must
 // be refused and counted instead of reaching the new entity's inbox.
    REQUIRE(tracker.release_slot(old));
    const NetId fresh{7u, 2u};
    REQUIRE(tracker.assign_slot(fresh));
    CHECK(!tracker.mark(old, 0x2u));
    CHECK(tracker.stale_mark_rejections() == 1u);
    CHECK(tracker.collect(1u).empty());
    CHECK(tracker.collected_marks() == 1u);

    REQUIRE(tracker.mark(fresh, 0x4u));
    const auto marks = tracker.collect(1u);
    REQUIRE(marks.size() == 1u);
    CHECK(marks[0].id == fresh);
    CHECK(marks[0].bits == 0x4u);
    CHECK(marks[0].slot_dirty);

 // Server path: despawn releases the slot, so a late mark is counted stale.
    ReplicationServer server(kSchema);
    server.set_slot_dirty_tracking(true);
    server.add_client(1u);
    const NetId spawned = server.spawn(make_state(2.0f, 0.0f, 0.0f, 20u, 1u));
    REQUIRE(server.despawn(spawned));
    server.mark_dirty(spawned);
    CHECK(server.stale_mark_rejections() == 1u);
    (void)server.build_snapshot(1u, 0u);
    CHECK(server.collected_marks() == 0u);

    const NetId next = server.spawn(make_state(4.0f, 0.0f, 0.0f, 30u, 1u));
    server.mark_dirty(next);
    (void)server.build_snapshot(1u, 1u);
    CHECK(server.collected_marks() == 1u);
    CHECK(server.stale_mark_rejections() == 1u);
}

TEST_CASE(net_replication_dirty_slots_independent_subscribers) {
    NetDirtySlots tracker;
    tracker.add_subscriber(1u);
    tracker.add_subscriber(2u);
    CHECK(tracker.subscriber_count() == 2u);

    const NetId id{11u, 3u};
    REQUIRE(tracker.assign_slot(id));
    REQUIRE(tracker.mark(id, 0x5u));

 // One mark feeds two independent inboxes. Client A consumes its copy and
 // sees nothing on a second collect while client B still holds its own.
    CHECK(tracker.collect(1u).size() == 1u);
    CHECK(tracker.collect(1u).empty());
    CHECK(tracker.collect(2u).size() == 1u);
    CHECK(tracker.collect(2u).empty());
    CHECK(tracker.collected_marks() == 2u);
    CHECK(tracker.stale_mark_rejections() == 0u);
    CHECK(tracker.lost_marks() == 0u);
}

TEST_CASE(net_replication_dirty_slots_reentrant_mark_is_deferred) {
    NetDirtySlots tracker;
    tracker.add_subscriber(1u);
    const NetId id{13u, 4u};
    REQUIRE(tracker.assign_slot(id));
    REQUIRE(tracker.mark(id, 0x1u));

    bool reentrant_accepted = true;
    const usize first = tracker.collect(1u, [&](const NetDirtySlots::CollectedMark& mark) {
        CHECK(mark.id == id);
        CHECK(mark.bits == 0x1u);
        CHECK(mark.slot_dirty);
 // The inbox is read-only while it is being visited.
        reentrant_accepted = tracker.mark(id, 0x2u);
    });
    CHECK(first == 1u);
    CHECK(!reentrant_accepted);
    CHECK(tracker.locked_mark_rejections() == 1u);
    CHECK(tracker.collected_marks() == 1u);

    const auto next = tracker.collect(1u);
    REQUIRE(next.size() == 1u);
    CHECK(next[0].id == id);
    CHECK(next[0].bits == 0x2u);
    CHECK(tracker.locked_mark_rejections() == 1u);
    CHECK(tracker.collected_marks() == 2u);
    CHECK(tracker.stale_mark_rejections() == 0u);
    CHECK(tracker.lost_marks() == 0u);
}

TEST_CASE(net_replication_dirty_slots_concurrent_disjoint_marks) {
 // Clamping: user bits are the low 63; the slot-dirty flag is never callable-
 // supplied.
    CHECK(NetDirtySlots::clamp_bits(~u64{0}) == NetDirtySlots::kFieldBits);
    CHECK((NetDirtySlots::clamp_bits(NetDirtySlots::kSlotDirtyBit) & NetDirtySlots::kSlotDirtyBit) == 0u);

    NetDirtySlots tracker;
    tracker.add_subscriber(9u);
    const NetId id{17u, 5u};
    REQUIRE(tracker.assign_slot(id));

    constexpr u64 kLowBits = 0x00000000000000FFull;
    constexpr u64 kHighBits = 0x000000000000FF00ull;
    std::atomic<u32> accepted{0u};
    const auto worker = [&](u64 bits) {
        for (u32 index = 0; index < 2'000u; ++index) {
            if (tracker.mark(id, bits)) {
                accepted.fetch_add(1u, std::memory_order_relaxed);
            }
        }
    };

    std::thread first(worker, kLowBits);
    std::thread second(worker, kHighBits);
    first.join();
    second.join();
    CHECK(accepted.load(std::memory_order_relaxed) == 4'000u);

    const auto marks = tracker.collect(9u);
    REQUIRE(marks.size() == 1u);
    CHECK(marks[0].id == id);
    CHECK(marks[0].bits == (kLowBits | kHighBits));
    CHECK(marks[0].slot_dirty);
    CHECK(tracker.lost_marks() == 0u);
    CHECK(tracker.stale_mark_rejections() == 0u);
    CHECK(tracker.locked_mark_rejections() == 0u);
    CHECK(tracker.collect(9u).empty());
}

// ---- opt-in packed dirty batches ---------------------------

// per-client inbox cells and a fixed u16 start/count descriptor array are the
// analogue. No wire/ABI change: this only removes one collect allocation.

TEST_CASE(net_replication_packed_gate_off_snapshot_parity) {
    PackedGateGuard guard(false);
    CHECK(!NetDirtySlots::packed_collect_enabled());

    const auto drive = [](ReplicationServer& server) {
        server.set_slot_dirty_tracking(true);
        server.add_client(1u);
        const NetId first = server.spawn(make_state(1.0f, 2.0f, 3.0f, 10u, 1u));
        const NetId second = server.spawn(make_state(-4.0f, 0.5f, 7.0f, 20u, 2u));
        std::vector<u8> bytes;
        const auto append = [&bytes](const std::vector<std::vector<u8>>& chunks) {
            const std::vector<u8> flat = flatten_chunks(chunks);
            bytes.insert(bytes.end(), flat.begin(), flat.end());
        };
        append(server.build_snapshot(1u, 0u));
        server.mark_dirty(first);
        append(server.build_snapshot(1u, 1u));
        server.mark_dirty(second);
        append(server.build_snapshot(1u, 2u));
        return bytes;
    };

    ReplicationServer legacy(kSchema);
    ReplicationServer candidate(kSchema);
    const std::vector<u8> legacy_bytes = drive(legacy);
    const std::vector<u8> candidate_bytes = drive(candidate);
    REQUIRE(legacy_bytes.size() == candidate_bytes.size());
    CHECK(legacy_bytes == candidate_bytes);
    CHECK(legacy.collected_marks() == candidate.collected_marks());
 // Gate OFF: no packed collect ran, so no snapshot allocation was avoided.
    CHECK(NetDirtySlots::packed_allocations_avoided() == 0u);
    CHECK(NetDirtySlots::packed_heap_allocations() == 0u);
    CHECK(NetDirtySlots::packed_overflow_refusals() == 0u);
    CHECK(NetDirtySlots::packed_buckets_visited() == 0u);
}

TEST_CASE(net_replication_packed_zero_allocation_eight_clients) {
    PackedGateGuard guard(true);
    REQUIRE(NetDirtySlots::packed_collect_enabled());

    ReplicationServer server(kSchema);
    server.set_slot_dirty_tracking(true);
    for (u32 client = 1u; client <= 8u; ++client) {
        server.add_client(client);
    }
    const NetId id = server.spawn(make_state(1.0f, 0.0f, 0.0f, 1u, 1u));
    for (u32 tick = 0u; tick < 100u; ++tick) {
        server.mark_dirty(id);
        for (u32 client = 1u; client <= 8u; ++client) {
            (void)server.build_snapshot(client, tick);
        }
    }
 // The counter measures the collect snapshot allocation only; unrelated
 // snapshot candidate vectors still allocate as before.
    CHECK(NetDirtySlots::packed_heap_allocations() == 0u);
    CHECK(NetDirtySlots::packed_allocations_avoided() == 800u);
    CHECK(NetDirtySlots::packed_overflow_refusals() == 0u);
    CHECK(NetDirtySlots::packed_marks_delivered() == 800u);
    CHECK(NetDirtySlots::packed_order_preserved_collects() == 800u);
    CHECK(server.collected_marks() == 800u);
}

TEST_CASE(net_replication_packed_offsets_and_order) {
    PackedGateGuard guard(true);
    NetDirtySlots tracker;
    for (u32 client = 1u; client <= 8u; ++client) {
        tracker.add_subscriber(client);
    }
    constexpr u32 kSlots = 4u;
    for (u32 slot = 1u; slot <= kSlots; ++slot) {
        const NetId id(slot, 7u);
        REQUIRE(tracker.assign_slot(id));
        REQUIRE(tracker.mark(id, slot));
    }

    u32 clients_visited = 0u;
    for (u32 client = 1u; client <= 8u; ++client) {
        PackedStorage storage;
        std::vector<NetId> delivered;
        const usize count = tracker.collect_into(
            client, storage.batch, [&delivered](std::span<const NetDirtySlots::CollectedMark> marks) {
                for (const NetDirtySlots::CollectedMark& mark : marks) {
                    delivered.push_back(mark.id);
                }
            });
        CHECK(count == kSlots);
        CHECK(storage.batch.order_preserved);
        CHECK(!storage.batch.overflowed);
        CHECK(storage.batch.entries == kSlots);
        CHECK(storage.batch.buckets_visited == kSlots);
        CHECK(storage.batch.marks_delivered == kSlots);
        for (usize i = 1u; i < storage.batch.entries; ++i) {
            const NetDirtySlots::PackedBucket& previous = storage.batch.buckets[i - 1u];
            const NetDirtySlots::PackedBucket& current = storage.batch.buckets[i];
            CHECK(static_cast<usize>(previous.start) + previous.count <= static_cast<usize>(current.start));
        }
        REQUIRE(delivered.size() == kSlots);
        for (usize i = 0u; i < delivered.size(); ++i) {
            CHECK(delivered[i] == NetId(static_cast<u32>(i + 1u), 7u));
        }
        if (!delivered.empty()) {
            ++clients_visited;
        }
    }
    CHECK(clients_visited == 8u);
    CHECK(NetDirtySlots::packed_allocations_avoided() == 8u);
}

TEST_CASE(net_replication_packed_zero_mark_bucket_skipped) {
    PackedGateGuard guard(true);
    NetDirtySlots tracker;
    tracker.add_subscriber(1u);
    for (u32 slot = 1u; slot <= 3u; ++slot) {
        REQUIRE(tracker.assign_slot(NetId(slot, 2u)));
    }
 // Inbox cells are created on first mark. Mark slot 2 once and drain it so
 // its cell survives with zero marks for this collect.
    REQUIRE(tracker.mark(NetId(2u, 2u), 0x4u));
    (void)tracker.collect(1u, [](const NetDirtySlots::CollectedMark&) {});
    REQUIRE(tracker.mark(NetId(1u, 2u), 0x1u));
    REQUIRE(tracker.mark(NetId(3u, 2u), 0x2u));

    PackedStorage storage;
    usize visits = 0u;
    usize marks_seen = 0u;
    const usize delivered = tracker.collect_into(
        1u, storage.batch, [&visits, &marks_seen](std::span<const NetDirtySlots::CollectedMark> marks) {
            ++visits;
            marks_seen += marks.size();
        });
    CHECK(delivered == 2u);
    CHECK(visits == 2u);
    CHECK(marks_seen == 2u);
    CHECK(storage.batch.entries == 3u);
    CHECK(storage.batch.buckets_visited == 2u);
    CHECK(storage.batch.buckets[0].count == 1u);
    CHECK(storage.batch.buckets[1].count == 0u); // slot 2 has no marks
    CHECK(storage.batch.buckets[1].start == 1u); // compacted past the empty bucket
    CHECK(storage.batch.buckets[2].start == 1u);
    CHECK(storage.batch.buckets[2].count == 1u);
    CHECK(NetDirtySlots::packed_entries_counted() == 3u);
    CHECK(NetDirtySlots::packed_buckets_visited() == 2u);
    CHECK(NetDirtySlots::packed_marks_delivered() == 2u);
}

TEST_CASE(net_replication_packed_overflow_falls_back) {
    PackedGateGuard guard(true);
    NetDirtySlots tracker;
    tracker.add_subscriber(1u);
    for (u32 slot = 1u; slot <= 4u; ++slot) {
        const NetId id(slot, 3u);
        REQUIRE(tracker.assign_slot(id));
        REQUIRE(tracker.mark(id, 0x1u));
    }

    PackedStorage storage;
    storage.batch.marks = std::span<NetDirtySlots::CollectedMark>(storage.marks.data(), 2u);
    usize visits = 0u;
    usize marks_seen = 0u;
    const usize delivered = tracker.collect_into(
        1u, storage.batch, [&visits, &marks_seen](std::span<const NetDirtySlots::CollectedMark> marks) {
            ++visits;
            marks_seen += marks.size();
        });
    CHECK(storage.batch.overflowed);
    CHECK(NetDirtySlots::packed_overflow_refusals() == 1u);
    CHECK(delivered == 4u);
    CHECK(visits == 4u); // the legacy visitor is per mark
    CHECK(marks_seen == 4u);
    CHECK(NetDirtySlots::packed_allocations_avoided() == 0u);
    CHECK(storage.marks[0].id == NetId{});
    CHECK(storage.marks[0].bits == 0u);
    CHECK(storage.marks[1].bits == 0u);
    CHECK(tracker.collect(1u).empty());
}

TEST_CASE(net_replication_packed_reentrant_mark_deferred) {
    PackedGateGuard guard(true);
    NetDirtySlots tracker;
    tracker.add_subscriber(1u);
    const NetId id{13u, 4u};
    REQUIRE(tracker.assign_slot(id));
    REQUIRE(tracker.mark(id, 0x1u));

    bool reentrant_accepted = true;
    PackedStorage first_storage;
    const usize first = tracker.collect_into(
        1u, first_storage.batch,
        [&reentrant_accepted, &id, &tracker](std::span<const NetDirtySlots::CollectedMark> marks) {
            CHECK(marks.size() == 1u);
            if (!marks.empty()) {
                CHECK(marks[0].id == id);
                CHECK(marks[0].bits == 0x1u);
                CHECK(marks[0].slot_dirty);
            }
            reentrant_accepted = tracker.mark(id, 0x2u);
        });
    CHECK(first == 1u);
    CHECK(!reentrant_accepted);
    CHECK(tracker.locked_mark_rejections() == 1u);

    PackedStorage second_storage;
    const usize next = tracker.collect_into(
        1u, second_storage.batch, [&id](std::span<const NetDirtySlots::CollectedMark> marks) {
            CHECK(marks.size() == 1u);
            if (!marks.empty()) {
                CHECK(marks[0].id == id);
                CHECK(marks[0].bits == 0x2u);
                CHECK(marks[0].slot_dirty);
            }
        });
    CHECK(next == 1u);
    CHECK(tracker.locked_mark_rejections() == 1u);
    CHECK(tracker.collected_marks() == 2u);
    CHECK(NetDirtySlots::packed_overflow_refusals() == 0u);
}
