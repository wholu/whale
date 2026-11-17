#include "whale/net/NetBitStream.h"
#include "whale/net/NetDormancy.h"
#include "whale/net/NetReplication.h"

#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

using namespace whale;
using namespace whale::net;

constexpr u32 kSchema = 0x22334455u;

NetEntityState make_state(f32 x, f32 z, u32 owner = 0u) {
    NetEntityState state;
    state.position = Vec3(x, 0.5f, z);
    state.rotation = Quat::identity();
    state.archetype = 1u;
    state.owner = owner;
    return state;
}

u32 apply_chunks(ReplicationServer& server, ReplicationClient& client, u32 client_id, u32 tick,
                 bool ack = true) {
    const auto chunks = server.build_snapshot(client_id, tick);
    u32 ack_tick = 0xFFFFFFFFu;
    for (const std::vector<u8>& chunk : chunks) {
        u32 applied = 0;
        if (client.receive_snapshot(chunk, applied)) {
            ack_tick = applied;
        }
    }
    if (ack && ack_tick != 0xFFFFFFFFu) {
        server.acknowledge(client_id, ack_tick);
    }
    return ack_tick;
}

} // namespace

TEST_CASE(net_dormancy_transitions_are_three_state) {
    DormancyTracker tracker;
    const NetId id(1u, 1u);
    tracker.add(id);
    CHECK(tracker.state(id) == DormancyState::Awake);
    CHECK(tracker.replicates(id));

    tracker.request_dormant(id, 10u);
    CHECK(tracker.state(id) == DormancyState::GoingDormant);
    CHECK(tracker.replicates(id)); // one final delta may still go out
    tracker.begin_tick(10u);
    CHECK(tracker.state(id) == DormancyState::GoingDormant);
    tracker.begin_tick(11u);
    CHECK(tracker.state(id) == DormancyState::Dormant);
    CHECK(!tracker.replicates(id));

    tracker.request_awake(id, 20u);
    CHECK(tracker.state(id) == DormancyState::Awake);
    CHECK(tracker.replicates(id));
}

TEST_CASE(net_dormancy_wake_is_reliable_until_acked) {
    DormancyTracker tracker;
    const NetId id(5u, 2u);
    tracker.add(id);
    tracker.request_dormant(id, 0u);
    tracker.begin_tick(1u);
    const u32 client = 3u;
    tracker.queue_wake(client, id);

    CHECK(tracker.wake_pending(client, id));
    for (u32 attempt = 0; attempt < 3; ++attempt) {
        const std::vector<NetId> pending = tracker.pending_wakes(client);
        REQUIRE(pending.size() == 1u);
        CHECK(pending.front() == id);
    }
    CHECK(!tracker.has_full_delta(client, id));

    tracker.acknowledge_wake(client, id);
    CHECK(!tracker.wake_pending(client, id));
    CHECK(tracker.has_full_delta(client, id));
    CHECK(tracker.take_full_delta(client, id));
    CHECK(!tracker.has_full_delta(client, id));
}

TEST_CASE(net_dormancy_wake_batch_roundtrips) {
    const std::vector<NetId> ids{NetId(2u, 1u), NetId(9u, 1u), NetId(17u, 3u)};
    const std::vector<u8> payload = encode_wake_batch(ids);
    std::vector<NetId> decoded;
    REQUIRE(decode_wake_batch(payload, decoded));
    CHECK(decoded == ids);

    std::vector<u8> truncated(payload.begin(), payload.end() - 1u);
    CHECK(!decode_wake_batch(truncated, decoded));
    std::vector<u8> trailing = payload;
    trailing.push_back(0u);
    CHECK(!decode_wake_batch(trailing, decoded));
}

TEST_CASE(net_dormant_entity_emits_zero_entity_bytes_and_wakes_with_full_delta) {
    ReplicationServer server(kSchema);
    ReplicationClient client(kSchema);
    constexpr u32 kClient = 1u;
    server.add_client(kClient);

    const NetId id = server.spawn(make_state(0.0f, 0.0f));
    REQUIRE(apply_chunks(server, client, kClient, 0u) == 0u);
    REQUIRE(client.entity_count() == 1u);

    // Change the state before sleeping so the final delta is observable.
    REQUIRE(server.update(id, make_state(1.0f, 0.0f)));
    server.set_dormant(id, true, 1u);
    server.begin_tick(1u);
    REQUIRE(apply_chunks(server, client, kClient, 1u) == 1u);
    CHECK(server.dormancy_state(id) == DormancyState::GoingDormant);
    CHECK(server.last_sent_record_count(kClient) == 1u);
    CHECK(client.find(id) != nullptr);
    CHECK_NEAR(client.find(id)->position.x, 1.0f, 0.01f);

    server.begin_tick(2u);
    REQUIRE(server.dormancy_state(id) == DormancyState::Dormant);
    REQUIRE(apply_chunks(server, client, kClient, 2u) == 2u);
    CHECK(server.last_sent_record_count(kClient) == 0u);
    // Empty snapshot header (19) plus the packet header (30).
    CHECK(server.bytes_sent_this_tick(kClient) == 49u);

    // Server-authoritative state changes while dormant must not leak.
    REQUIRE(server.update(id, make_state(9.0f, 0.0f)));
    REQUIRE(apply_chunks(server, client, kClient, 3u) == 3u);
    CHECK(server.last_sent_record_count(kClient) == 0u);
    CHECK_NEAR(client.find(id)->position.x, 1.0f, 0.01f);

    server.set_dormant(id, false, 4u);
    const auto first_wake = server.build_wake_messages(kClient, 4u);
    REQUIRE(first_wake.size() == 1u);
    std::vector<NetId> woken;
    REQUIRE(decode_wake_batch(first_wake.front(), woken));
    REQUIRE(woken.size() == 1u);
    CHECK(woken.front() == id);

    // Before the ack the reliable wake is repeated on every call.
    CHECK(!server.build_wake_messages(kClient, 4u).empty());
    server.acknowledge_wake(kClient, id);
    REQUIRE(apply_chunks(server, client, kClient, 4u, false) == 4u);
    CHECK_NEAR(client.find(id)->position.x, 9.0f, 0.01f);
    CHECK(server.last_sent_record_count(kClient) == 1u);

    // The full delta survives until the carrying snapshot is acked.
    server.begin_tick(5u);
    REQUIRE(apply_chunks(server, client, kClient, 5u, false) == 5u);
    CHECK(server.last_sent_record_count(kClient) == 1u);
    server.acknowledge(kClient, 5u);
    server.begin_tick(6u);
    REQUIRE(apply_chunks(server, client, kClient, 6u) == 6u);
    CHECK(server.last_sent_record_count(kClient) == 0u);

    server.acknowledge_wake(kClient, id);
    CHECK(server.build_wake_messages(kClient, 6u).empty());
}

TEST_CASE(net_hidden_entity_is_never_decoded) {
    ReplicationServer server(kSchema);
    ReplicationClient client(kSchema);
    constexpr u32 kClient = 2u;
    server.add_client(kClient);

    const NetId visible = server.spawn(make_state(0.0f, 0.0f));
    REQUIRE(apply_chunks(server, client, kClient, 0u) == 0u);
    CHECK(client.find(visible) != nullptr);

    REQUIRE(server.update(visible, make_state(3.0f, 0.0f)));
    server.set_hidden(visible, true);
    REQUIRE(apply_chunks(server, client, kClient, 1u) == 1u);
    CHECK(server.last_sent_record_count(kClient) == 0u);
    CHECK_NEAR(client.find(visible)->position.x, 0.0f, 0.01f);

    const NetId never_known = server.spawn(make_state(5.0f, 0.0f));
    server.set_hidden(never_known, true);
    REQUIRE(apply_chunks(server, client, kClient, 2u) == 2u);
    CHECK(client.find(never_known) == nullptr);
    CHECK(!server.client_knows(kClient, never_known));
}

TEST_CASE(net_interest_filters_by_caller_provided_team) {
    ReplicationServer server(kSchema);
    ReplicationClient client(kSchema);
    constexpr u32 kClient = 9u;
    constexpr u32 kPlayer = 101u;
    server.add_client(kClient);
    server.set_client_player(kClient, kPlayer);
    server.set_client_team(kClient, 5u);
    server.set_team_relevance(TeamRelevance::SameTeam);
    server.configure_interest(InterestSettings{
        .cell_size = 32.0f,
        .world_half_extent = 512.0f,
        .radius = 1000.0f,
        .leave_radius = 1000.0f,
        .view_cone_cos = -1.0f,
        .view_cone_near_radius = 2.0f,
    });
    server.set_client_viewpoint(kClient, Vec3(0.0f, 0.0f, 0.0f));

    const NetId ally = server.spawn(make_state(1.0f, 0.0f));
    const NetId enemy = server.spawn(make_state(2.0f, 0.0f));
    const NetId neutral = server.spawn(make_state(3.0f, 0.0f));
    const NetId owned_enemy = server.spawn(make_state(5000.0f, 0.0f, kPlayer));
    server.set_entity_team(ally, 5u);
    server.set_entity_team(enemy, 6u);
    server.set_entity_team(owned_enemy, 6u);

    u32 ack_tick = 0;
    REQUIRE(apply_chunks(server, client, kClient, 0u) == 0u);
    CHECK(server.client_knows(kClient, ally));
    CHECK(!server.client_knows(kClient, enemy));
    CHECK(server.client_knows(kClient, neutral));
    CHECK(server.client_knows(kClient, owned_enemy));

    // Enemy-only interest flips the same caller-provided data without any
    // change to entity states. Owned and neutral entities still pass.
    server.set_team_relevance(TeamRelevance::DifferentTeam);
    const std::vector<NetId> relevant = server.relevant_entities(kClient);
    CHECK(std::find(relevant.begin(), relevant.end(), ally) == relevant.end());
    CHECK(std::find(relevant.begin(), relevant.end(), enemy) != relevant.end());
    CHECK(std::find(relevant.begin(), relevant.end(), neutral) != relevant.end());
    CHECK(std::find(relevant.begin(), relevant.end(), owned_enemy) != relevant.end());

    // All is the compatibility default and restores the unfiltered view.
    server.set_team_relevance(TeamRelevance::All);
    const std::vector<NetId> all = server.relevant_entities(kClient);
    CHECK(std::find(all.begin(), all.end(), ally) != all.end());
    CHECK(std::find(all.begin(), all.end(), enemy) != all.end());
    (void)ack_tick;
}

TEST_CASE(net_interest_culls_by_distance_and_keeps_owned) {
    ReplicationServer server(kSchema);
    ReplicationClient client(kSchema);
    constexpr u32 kClient = 4u;
    constexpr u32 kPlayer = 77u;
    server.add_client(kClient);
    server.set_client_player(kClient, kPlayer);
    server.configure_interest(InterestSettings{
        .cell_size = 16.0f,
        .world_half_extent = 512.0f,
        .radius = 40.0f,
        .leave_radius = 44.0f,
        .view_cone_cos = -1.0f,
        .view_cone_near_radius = 2.0f,
    });
    server.set_client_viewpoint(kClient, Vec3(0.0f, 0.0f, 0.0f));

    const NetId near = server.spawn(make_state(10.0f, 0.0f));
    const NetId far = server.spawn(make_state(200.0f, 0.0f));
    const NetId owned = server.spawn(make_state(300.0f, 0.0f, kPlayer));

    REQUIRE(apply_chunks(server, client, kClient, 0u) == 0u);
    CHECK(server.client_knows(kClient, near));
    CHECK(!server.client_knows(kClient, far));
    CHECK(server.client_knows(kClient, owned));

    const std::vector<NetId> relevant = server.relevant_entities(kClient);
    CHECK(std::find(relevant.begin(), relevant.end(), near) != relevant.end());
    CHECK(std::find(relevant.begin(), relevant.end(), far) == relevant.end());
    CHECK(std::find(relevant.begin(), relevant.end(), owned) != relevant.end());

    server.begin_tick(1u);
    server.set_client_viewpoint(kClient, Vec3(200.0f, 0.0f, 0.0f));
    REQUIRE(server.update(far, make_state(205.0f, 0.0f)));
    REQUIRE(apply_chunks(server, client, kClient, 1u) == 1u);
    CHECK(server.client_knows(kClient, far));
    CHECK_NEAR(client.find(far)->position.x, 205.0f, 0.01f);
}

// ----: same-update stop/restart arbitration ----------------

// RAII discipline for the process-wide switch, its counters and observer: the
// previous gate is restored on scope exit even if a check fails early.
struct ArbitrationScope {
    explicit ArbitrationScope(bool enabled)
        : previous_(DormancyTracker::same_tick_arbitration_enabled()) {
        DormancyTracker::set_same_tick_arbitration_enabled(enabled);
        DormancyTracker::reset_arbitration_counters();
    }
    ~ArbitrationScope() {
        DormancyTracker::set_same_tick_arbitration_enabled(previous_);
        DormancyTracker::reset_arbitration_counters();
    }
    ArbitrationScope(const ArbitrationScope&) = delete;
    ArbitrationScope& operator=(const ArbitrationScope&) = delete;

    bool previous_;
};

u32 g_observer_calls = 0u;
void count_arbitration(NetId, DormancyState, u32) {
    ++g_observer_calls;
}

// Puts an entity into Dormant via the existing settle tick.
void make_dormant(ReplicationServer& server, NetId id, u32 tick) {
    server.set_dormant(id, true, tick);
    server.begin_tick(tick + 1u);
}

TEST_CASE(net_dormancy_gate_off_start_then_stop_is_byte_identical) {
    ArbitrationScope gate(false);
    ReplicationServer server(kSchema);
    ReplicationClient client(kSchema);
    constexpr u32 kClient = 1u;
    server.add_client(kClient);

    const NetId id = server.spawn(make_state(0.0f, 0.0f));
    REQUIRE(apply_chunks(server, client, kClient, 0u) == 0u);
    REQUIRE(client.find(id) != nullptr);
    make_dormant(server, id, 1u);
    REQUIRE(server.dormancy_state(id) == DormancyState::Dormant);

    // Tick 3: legacy start queues the reliable wake, legacy stop then strands
    // replication by going GoingDormant again before the wake is acked.
    server.set_dormant(id, false, 3u);
    server.set_dormant(id, true, 3u);
    server.begin_tick(4u);

    CHECK(server.dormancy_state(id) == DormancyState::Dormant);
    CHECK(!server.dormancy().replicates(id));
    // New diagnostics stay silent while the gate is OFF; the legacy wake is
    // still pending and byte-identical.
    CHECK(server.dormancy().wake_records() == 0u);
    CHECK(server.dormancy().dormant_transitions() == 0u);
    CHECK(server.dormancy().stale_wakes_suppressed() == 0u);
    CHECK(server.dormancy().wake_pending(kClient, id));

    REQUIRE(apply_chunks(server, client, kClient, 4u) == 4u);
    CHECK(server.last_sent_record_count(kClient) == 0u);
    // Empty snapshot header (19) plus the packet header (30), as before.
    CHECK(server.bytes_sent_this_tick(kClient) == 49u);
}

TEST_CASE(net_dormancy_gate_on_start_then_stop_keeps_replication) {
    ArbitrationScope gate(true);
    ReplicationServer server(kSchema);
    ReplicationClient client(kSchema);
    constexpr u32 kClient = 1u;
    constexpr u32 kStranger = 2u;
    server.add_client(kClient);
    server.add_client(kStranger);

    const NetId id = server.spawn(make_state(0.0f, 0.0f));
    REQUIRE(apply_chunks(server, client, kClient, 0u) == 0u);
    REQUIRE(client.find(id) != nullptr);
    CHECK(!server.client_knows(kStranger, id));
    make_dormant(server, id, 1u);
    REQUIRE(server.dormancy_state(id) == DormancyState::Dormant);
    DormancyTracker::reset_arbitration_counters();

    // Start (wake emitted for a genuinely dormant entity) then stop in one
    // tick. The restart must win so replication is not stranded.
    server.set_dormant(id, false, 3u);
    server.set_dormant(id, true, 3u);
    server.begin_tick(4u);

    CHECK(server.dormancy_state(id) == DormancyState::Awake);
    CHECK(server.dormancy().replicates(id));
    CHECK(server.dormancy().wake_records() == 1u);
    CHECK(server.dormancy().dormant_transitions() == 0u);

    // Exactly one Wake record for exactly the one client that knew the entity.
    const auto wake = server.build_wake_messages(kClient, 3u);
    REQUIRE(wake.size() == 1u);
    std::vector<NetId> decoded;
    REQUIRE(decode_wake_batch(wake.front(), decoded));
    REQUIRE(decoded.size() == 1u);
    CHECK(decoded.front() == id);
    CHECK(server.build_wake_messages(kStranger, 3u).empty());

    const u32 known_clients = (server.client_knows(kClient, id) ? 1u : 0u) +
                              (server.client_knows(kStranger, id) ? 1u : 0u);
    REQUIRE(known_clients == 1u);
    CHECK(server.dormancy().wake_records() == known_clients);
    server.acknowledge_wake(kClient, id);
    CHECK(server.dormancy().has_full_delta(kClient, id));
    CHECK(server.dormancy().full_delta_clients() == known_clients);
    CHECK(const_cast<DormancyTracker&>(server.dormancy()).take_full_delta(kClient, id));
    CHECK(!server.dormancy().has_full_delta(kClient, id));
}

TEST_CASE(net_dormancy_gate_on_stop_then_start_suppresses_stale_wake) {
    ArbitrationScope gate(true);
    ReplicationServer server(kSchema);
    ReplicationClient client(kSchema);
    constexpr u32 kClient = 1u;
    server.add_client(kClient);

    const NetId id = server.spawn(make_state(0.0f, 0.0f));
    REQUIRE(apply_chunks(server, client, kClient, 0u) == 0u);
    REQUIRE(client.find(id) != nullptr);

    // Two live drivers in one tick: physics sleeps, gameplay stays active.
    // The stop never reaches dormancy, so the wake the host queues is stale.
    server.set_physics_sleeping(id, true, 5u);
    server.set_gameplay_active(id, true, 5u);
    server.begin_tick(6u);

    CHECK(server.dormancy_state(id) == DormancyState::Awake);
    CHECK(server.dormancy().replicates(id));
    CHECK(server.dormancy().pending_wakes(kClient).size() == 0u);
    CHECK(server.dormancy().wake_records() == 0u);
    CHECK(server.dormancy().stale_wakes_suppressed() == 1u);
    CHECK(server.dormancy().dormant_transitions() == 0u);
    CHECK(!server.dormancy().has_full_delta(kClient, id));
    CHECK(server.build_wake_messages(kClient, 6u).empty());
}

TEST_CASE(net_dormancy_multi_driver_same_tick_vs_separate_ticks) {
    ArbitrationScope gate(true);

    // Same tick: both drivers request dormancy -> one arbitrated transition and
    // one wake, not one transition per partial request.
    {
        ReplicationServer server(kSchema);
        ReplicationClient client(kSchema);
        constexpr u32 kClient = 1u;
        server.add_client(kClient);
        const NetId id = server.spawn(make_state(0.0f, 0.0f));
        REQUIRE(apply_chunks(server, client, kClient, 0u) == 0u);

        server.set_physics_sleeping(id, true, 10u);
        server.set_gameplay_active(id, false, 10u);
        server.begin_tick(11u);
        CHECK(server.dormancy_state(id) == DormancyState::Dormant);
        CHECK(server.dormancy().dormant_transitions() == 1u);

        server.set_gameplay_active(id, true, 12u);
        CHECK(server.dormancy().wake_records() == 1u);
        CHECK(server.dormancy().pending_wakes(kClient).size() == 1u);
    }

    // Separate ticks keep the existing behavior: Dormant, one queued wake,
    // and an ack that clears the full-delta latch.
    DormancyTracker::reset_arbitration_counters();
    {
        ReplicationServer server(kSchema);
        ReplicationClient client(kSchema);
        constexpr u32 kClient = 1u;
        server.add_client(kClient);
        const NetId id = server.spawn(make_state(0.0f, 0.0f));
        REQUIRE(apply_chunks(server, client, kClient, 0u) == 0u);

        server.set_physics_sleeping(id, true, 20u);
        server.begin_tick(21u);
        CHECK(server.dormancy_state(id) == DormancyState::Dormant);
        CHECK(server.dormancy().dormant_transitions() == 1u);

        server.set_gameplay_active(id, true, 22u);
        CHECK(server.dormancy().pending_wakes(kClient).size() == 1u);
        CHECK(server.dormancy().wake_records() == 1u);
        server.acknowledge_wake(kClient, id);
        CHECK(server.dormancy().full_delta_clients() == 1u);
        CHECK(const_cast<DormancyTracker&>(server.dormancy()).take_full_delta(kClient, id));
        CHECK(!const_cast<DormancyTracker&>(server.dormancy()).take_full_delta(kClient, id));
    }
}

TEST_CASE(net_dormancy_gate_on_idempotent_toggles_and_reset) {
    ArbitrationScope gate(true);
    g_observer_calls = 0u;
    DormancyTracker::set_arbitration_observer(&count_arbitration);

    ReplicationServer server(kSchema);
    ReplicationClient client(kSchema);
    constexpr u32 kClient = 1u;
    server.add_client(kClient);
    const NetId id = server.spawn(make_state(0.0f, 0.0f));
    REQUIRE(apply_chunks(server, client, kClient, 0u) == 0u);
    make_dormant(server, id, 1u);
    DormancyTracker::reset_arbitration_counters();
    g_observer_calls = 0u;
    DormancyTracker::set_arbitration_observer(&count_arbitration);

    // 20 alternating start/stop requests inside one tick collapse to a single
    // decided transition and at most one wake batch per client.
    for (u32 i = 0u; i < 20u; ++i) {
        server.set_dormant(id, (i % 2u) == 0u, 3u);
    }
    server.begin_tick(4u);

    CHECK(server.dormancy_state(id) == DormancyState::Awake);
    CHECK(DormancyTracker::observer_calls() <= 1u);
    CHECK(g_observer_calls <= 1u);
    CHECK(server.build_wake_messages(kClient, 3u).size() <= 1u);
    CHECK(server.dormancy().wake_records() <= 1u);

    DormancyTracker::reset_arbitration_counters();
    CHECK(DormancyTracker::dormant_transitions() == 0u);
    CHECK(DormancyTracker::wake_records() == 0u);
    CHECK(DormancyTracker::stale_wakes_suppressed() == 0u);
    CHECK(DormancyTracker::full_delta_clients() == 0u);
    CHECK(DormancyTracker::observer_calls() == 0u);
    CHECK(DormancyTracker::arbitration_observer() == nullptr);
}
