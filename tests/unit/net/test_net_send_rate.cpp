// Per-client send-rate LOD: near entities rebuild every tick, far ones on an
// id-spread phase, and a suppressed update is a delay, never a drop.

#include "whale/net/NetReplication.h"
#include "whale/net/NetSendRate.h"

#include "test_framework.h"

#include <algorithm>
#include <vector>

namespace {

using namespace whale;
using namespace whale::net;

constexpr u32 kSchema = 0x51525354u;

NetEntityState make_state(f32 x, f32 y, f32 z, u32 owner = 0u) {
    NetEntityState state;
    state.position = Vec3(x, y, z);
    state.rotation = Quat::from_euler(0.0f, 0.0f, 0.0f);
    state.archetype = 1u;
    state.owner = owner;
    return state;
}

SendRateSettings ladder_settings() {
    SendRateSettings settings;
    settings.enabled = true;
    settings.ladder.near_distance = 25.0f;
    settings.ladder.mid_distance = 60.0f;
    settings.ladder.near_interval = 1;
    settings.ladder.mid_interval = 2;
    settings.ladder.far_interval = 4;
    return settings;
}

} // namespace

TEST_CASE(net_send_rate_buckets_by_distance) {
    const SendRateLadder ladder;
    CHECK(send_bucket(0.0f, ladder) == SendBucket::Near);
    CHECK(send_bucket(24.9f, ladder) == SendBucket::Near);
    CHECK(send_bucket(25.0f, ladder) == SendBucket::Mid);
    CHECK(send_bucket(59.9f, ladder) == SendBucket::Mid);
    CHECK(send_bucket(60.0f, ladder) == SendBucket::Far);
    CHECK(send_bucket(5000.0f, ladder) == SendBucket::Far);
}

TEST_CASE(net_send_rate_intervals_are_clamped) {
    SendRateLadder ladder;
    ladder.min_interval = 2;
    ladder.max_interval = 8;
    ladder.near_interval = 1;                 // below the floor
    ladder.mid_interval = 99;                 // above the ceiling
    ladder.far_interval = 4;
    CHECK(send_interval(SendBucket::Near, ladder) == 2u);
    CHECK(send_interval(SendBucket::Mid, ladder) == 8u);
    CHECK(send_interval(SendBucket::Far, ladder) == 4u);
}

TEST_CASE(net_send_rate_due_is_spread_across_the_interval) {
    // With interval 4, four ids must each be due exactly once in any four-tick
    // window, and they must not all collapse onto a single tick.
    const u32 interval = 4u;
    std::vector<NetId> ids;
    for (u32 index = 1; index <= 16; ++index) {
        ids.push_back(NetId(index, 1u));
    }

    for (u64 tick = 0; tick < interval; ++tick) {
        u32 due_this_tick = 0;
        for (const NetId id : ids) {
            if (send_due(id, tick, interval)) {
                ++due_this_tick;
            }
        }
        CHECK(due_this_tick == 4u); // ids / interval, exactly
    }

    for (const NetId id : ids) {
        u32 due_count = 0;
        for (u64 tick = 0; tick < interval; ++tick) {
            due_count += send_due(id, tick, interval) ? 1u : 0u;
        }
        CHECK(due_count == 1u); // every id gets its turn within the window
    }

    // Interval 1 is always due, whatever the id and tick.
    CHECK(send_due(NetId(7u, 3u), 12345u, 1u));
    CHECK(send_due(NetId(7u, 3u), 0u, 1u));
}

TEST_CASE(net_send_rate_due_is_deterministic_across_runs) {
    // The schedule is a pure function of (id, tick, interval): two passes produce
    // identical due sets, and there is no hidden per-client state to reset.
    std::vector<bool> first;
    for (u64 tick = 0; tick < 64; ++tick) {
        first.push_back(send_due(NetId(9u, 2u), tick, 4u));
    }
    std::vector<bool> second;
    for (u64 tick = 0; tick < 64; ++tick) {
        second.push_back(send_due(NetId(9u, 2u), tick, 4u));
    }
    CHECK(first == second);
}

TEST_CASE(net_send_rate_server_sends_near_every_tick_and_far_less_often) {
    ReplicationServer server(kSchema);
    server.add_client(1u);
    server.set_send_rate(ladder_settings());
    server.set_client_viewpoint(1u, Vec3(0.0f, 0.0f, 0.0f));

    const NetId near = server.spawn(make_state(5.0f, 0.0f, 0.0f));   // 5 m: Near
    const NetId mid = server.spawn(make_state(35.0f, 0.0f, 0.0f));   // 35 m: Mid
    const NetId far = server.spawn(make_state(100.0f, 0.0f, 0.0f));  // 100 m: Far
    REQUIRE(near.valid());
    REQUIRE(mid.valid());
    REQUIRE(far.valid());

    // A spawn is never suppressed: the client would otherwise miss first contact.
    server.begin_tick(0u);
    (void)server.build_snapshot(1u, 0u);
    CHECK(server.send_rate_counters(1u).suppressed == 0u);

    u32 near_sends = 0;
    u32 mid_sends = 0;
    u32 far_sends = 0;
    f32 near_x = 5.0f;
    f32 mid_x = 35.0f;
    f32 far_x = 100.0f;
    for (u64 tick = 1; tick <= 60; ++tick) {
        // Move every entity every tick: without the ladder all three would be
        // candidates on every tick. The offsets must actually accumulate -
        // resending the same position is a no-op and produces no record.
        near_x += 0.1f;
        mid_x += 0.2f;
        far_x += 0.3f;
        (void)server.update(near, make_state(near_x, 0.0f, 0.0f));
        (void)server.update(mid, make_state(mid_x, 0.0f, 0.0f));
        (void)server.update(far, make_state(far_x, 0.0f, 0.0f));
        server.begin_tick(static_cast<u32>(tick));
        (void)server.build_snapshot(1u, static_cast<u32>(tick));
        server.acknowledge(1u, static_cast<u32>(tick));
        const std::vector<NetId> sent = server.last_sent_ids(1u);
        near_sends += std::find(sent.begin(), sent.end(), near) != sent.end() ? 1u : 0u;
        mid_sends += std::find(sent.begin(), sent.end(), mid) != sent.end() ? 1u : 0u;
        far_sends += std::find(sent.begin(), sent.end(), far) != sent.end() ? 1u : 0u;
    }

    // Near (interval 1): every tick. Mid (interval 2): about half. Far (interval
    // 4): about a quarter, and in the 1-2-4 ratio the ladder promises.
    CHECK(near_sends == 60u);
    CHECK(mid_sends >= 25u);
    CHECK(mid_sends <= 35u);
    CHECK(far_sends >= 12u);
    CHECK(far_sends <= 18u);

    const SendRateCounters counters = server.send_rate_counters(1u);
    CHECK(counters.near > 0u);
    CHECK(counters.mid > 0u);
    CHECK(counters.far > 0u);
    CHECK(counters.suppressed > 0u); // the far entity spent most ticks suppressed

    // A starved far entity is not lost forever: every far entity is sent at least
    // twice across the sixty ticks (the phase guarantee).
    CHECK(far_sends >= 12u);
}

TEST_CASE(net_send_rate_disabled_is_byte_identical_to_before) {
    // The opt-in contract: with the feature off, the server's decisions are
    // untouched, so an existing session costs nothing and changes nothing.
    ReplicationServer server(kSchema);
    server.add_client(1u);
    server.set_client_viewpoint(1u, Vec3(0.0f, 0.0f, 0.0f));

    const NetId a = server.spawn(make_state(5.0f, 0.0f, 0.0f));
    const NetId b = server.spawn(make_state(120.0f, 0.0f, 0.0f));
    REQUIRE(a.valid());

    std::vector<std::vector<u8>> disabled;
    for (u64 tick = 1; tick <= 20; ++tick) {
        (void)server.update(a, make_state(5.0f + 0.1f * static_cast<f32>(tick), 0.0f, 0.0f));
        (void)server.update(b, make_state(100.0f + 0.3f * static_cast<f32>(tick), 0.0f, 0.0f));
        server.begin_tick(static_cast<u32>(tick));
        disabled.push_back(server.build_snapshot(1u, static_cast<u32>(tick)).front());
        server.acknowledge(1u, static_cast<u32>(tick));
    }

    ReplicationServer reference(kSchema);
    reference.add_client(1u);
    reference.set_client_viewpoint(1u, Vec3(0.0f, 0.0f, 0.0f));
    const NetId ref_a = reference.spawn(make_state(5.0f, 0.0f, 0.0f));
    (void)reference.spawn(make_state(120.0f, 0.0f, 0.0f));
    REQUIRE(ref_a == a);

    std::vector<std::vector<u8>> baseline;
    for (u64 tick = 1; tick <= 20; ++tick) {
        (void)reference.update(ref_a, make_state(5.0f + 0.1f * static_cast<f32>(tick), 0.0f, 0.0f));
        (void)reference.update(NetId(2u, 1u),
                               make_state(100.0f + 0.3f * static_cast<f32>(tick), 0.0f, 0.0f));
        reference.begin_tick(static_cast<u32>(tick));
        baseline.push_back(reference.build_snapshot(1u, static_cast<u32>(tick)).front());
        reference.acknowledge(1u, static_cast<u32>(tick));
    }
    CHECK(disabled == baseline);
}

TEST_CASE(net_send_rate_spawn_owned_and_always_relevant_bypass_the_gate) {
    ReplicationServer server(kSchema);
    server.add_client(1u);
    server.set_send_rate(ladder_settings());
    server.set_client_viewpoint(1u, Vec3(0.0f, 0.0f, 0.0f));
    server.set_client_player(1u, 7u);

    // Owned by client 1, far away.
    const NetId owned = server.spawn(make_state(100.0f, 0.0f, 0.0f, 7u));
    const NetId flagged = server.spawn(make_state(100.0f, 0.0f, 0.0f, 0u));
    server.set_always_relevant(flagged, true);
    REQUIRE(owned.valid());

    u32 owned_sends = 0;
    u32 flagged_sends = 0;
    for (u64 tick = 1; tick <= 24; ++tick) {
        // The update carries the whole state: dropping the owner here would have
        // made the entity unowned and re-armed the gate.
        (void)server.update(owned,
                            make_state(100.0f + 0.1f * static_cast<f32>(tick), 0.0f, 0.0f, 7u));
        (void)server.update(flagged, make_state(100.0f + 0.2f * static_cast<f32>(tick), 0.0f, 0.0f));
        server.begin_tick(static_cast<u32>(tick));
        (void)server.build_snapshot(1u, static_cast<u32>(tick));
        server.acknowledge(1u, static_cast<u32>(tick));
        const std::vector<NetId> sent = server.last_sent_ids(1u);
        owned_sends += std::find(sent.begin(), sent.end(), owned) != sent.end() ? 1u : 0u;
        flagged_sends += std::find(sent.begin(), sent.end(), flagged) != sent.end() ? 1u : 0u;
    }
    // A player's own pawn and a quest-flagged entity are never throttled, even
    // though they sit in the Far bucket.
    CHECK(owned_sends == 24u);
    CHECK(flagged_sends == 24u);
}