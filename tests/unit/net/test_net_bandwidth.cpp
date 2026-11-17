#include "whale/net/NetBandwidth.h"
#include "whale/net/NetReplication.h"

#include "test_framework.h"

#include <cmath>
#include <limits>
#include <vector>

namespace {

using namespace whale;
using namespace whale::net;

constexpr u32 kSchema = 0x13572468u;

NetEntityState state_at(f32 x, f32 z, u32 user_state) {
    NetEntityState state;
    state.position = Vec3(x, 0.5f, z);
    state.rotation = Quat::identity();
    state.archetype = 1u;
    state.user_state = user_state;
    return state;
}

u64 apply_available(ReplicationServer& server, ReplicationClient& client, u32 client_id, u32 tick) {
    const auto chunks = server.build_snapshot(client_id, tick);
    u64 bytes = 0;
    for (const std::vector<u8>& chunk : chunks) {
        bytes += chunk.size();
        u32 applied = 0;
        if (client.receive_snapshot(chunk, applied)) {
            server.acknowledge(client_id, applied);
        }
    }
    return bytes;
}

// Observer fixture for the enforcement-transition tests. The observer is
// opt-in, so every test starts from the unchanged default behavior.
struct EnforcementEvent {
    u32 client_id = 0u;
    f64 kbps = 0.0;
    bool enforcing = false;
};

struct EnforcementLog {
    std::vector<EnforcementEvent> events;
};

void record_enforcement(void* user, u32 client_id, f64 kbps, bool enforcing) {
    static_cast<EnforcementLog*>(user)->events.push_back({client_id, kbps, enforcing});
}

BandwidthSettings enforced_settings() {
    BandwidthSettings settings;
    settings.bytes_per_second = 24 * 1024;
    settings.snapshot_hz = 30;
    return settings;
}

BandwidthSettings unlimited_settings() {
    return BandwidthSettings{}; // bytes_per_second == 0
}

} // namespace

TEST_CASE(net_bandwidth_matches_24kb_per_second_at_30hz) {
    BandwidthSettings settings;
    settings.bytes_per_second = 24 * 1024;
    settings.snapshot_hz = 30;
    CHECK(settings.bytes_per_tick() == 819u);
    CHECK(settings.bytes_per_tick() * 30u <= settings.bytes_per_second);
}

TEST_CASE(net_bandwidth_refuses_over_budget_and_resets_next_tick) {
    BandwidthSettings settings;
    settings.bytes_per_second = 900;
    settings.snapshot_hz = 30;
    BandwidthBudget budget(settings);
    CHECK(budget.limit() == 30u);

    budget.begin_tick(1u);
    CHECK(budget.consume(1u, 20u));
    CHECK(budget.consume(1u, 10u));
    CHECK(!budget.consume(1u, 1u));
    CHECK(budget.used(1u) == 30u);
    CHECK(budget.total(1u) == 30u);

    budget.begin_tick(1u);
    CHECK(budget.consume(1u, 30u));
    CHECK(budget.total(1u) == 60u);

    // Other clients have independent budgets: client 2's tick resets only its
    // own counter, so client 1's usage from the previous tick is untouched.
    budget.begin_tick(2u);
    CHECK(budget.consume(2u, 30u));
    CHECK(budget.used(2u) == 30u);
    CHECK(budget.used(1u) == 30u);
}

TEST_CASE(net_bandwidth_unlimited_accepts_everything) {
    BandwidthSettings settings;
    settings.bytes_per_second = 0;
    BandwidthBudget budget(settings);
    CHECK(budget.unlimited());
    budget.begin_tick(9u);
    CHECK(budget.consume(9u, 1'000'000u));
    CHECK(budget.total(9u) == 1'000'000u);
}

TEST_CASE(net_bandwidth_defers_records_and_age_lifts_them) {
    BandwidthSettings settings;
    settings.bytes_per_second = 6000u; // 200 bytes per snapshot at 30 Hz
    settings.snapshot_hz = 30u;

    ReplicationServer server(kSchema);
    ReplicationClient client(kSchema);
    constexpr u32 kClient = 1u;
    server.add_client(kClient);
    server.set_bandwidth_budget(settings);

    std::vector<NetId> ids;
    for (u32 index = 0; index < 10u; ++index) {
        ids.push_back(server.spawn(state_at(static_cast<f32>(index), 0.0f, index)));
    }

    const u64 first_bytes = apply_available(server, client, kClient, 0u);
    CHECK(first_bytes <= 200u);
    CHECK(server.last_sent_record_count(kClient) < 10u);
    CHECK(server.bytes_sent_this_tick(kClient) <= 200u);
    const u32 first_sent = server.last_sent_record_count(kClient);

    for (u32 tick = 1u; tick < 8u; ++tick) {
        (void)apply_available(server, client, kClient, tick);
        CHECK(server.bytes_sent_this_tick(kClient) <= 200u);
    }
    CHECK(client.entity_count() == ids.size());
    CHECK(first_sent >= 1u);

    // A change while starved must survive: baseline advances only for sent
    // records, so the entity is still diffed against its last known state.
    for (u32 index = 0; index < ids.size(); ++index) {
        REQUIRE(server.update(ids[index], state_at(static_cast<f32>(index) + 50.0f, 5.0f,
                                                  index + 100u)));
    }
    for (u32 tick = 8u; tick < 24u; ++tick) {
        (void)apply_available(server, client, kClient, tick);
    }
    for (const NetId id : ids) {
        const NetEntityState* state = client.find(id);
        REQUIRE(state != nullptr);
        CHECK_NEAR(state->position.z, 5.0f, 0.01f);
        CHECK(state->user_state >= 100u);
    }
}

TEST_CASE(net_bandwidth_priority_round_robin_and_drop_order_are_deterministic) {
    BandwidthSettings settings;
    settings.bytes_per_second = 6000u; // exactly 200 wire bytes per snapshot
    settings.snapshot_hz = 30u;

    const auto run = [&settings](std::vector<std::vector<NetId>>& sent, u64& transcript,
                                 ReplicationScheduleSettings schedule) {
        ReplicationServer server(kSchema);
        constexpr u32 kClient = 5u;
        server.add_client(kClient);
        server.set_bandwidth_budget(settings);
        server.set_schedule_settings(schedule);
        for (u32 index = 0; index < 6u; ++index) {
            // Same position, owner, gameplay, and age => one priority tie run.
            (void)server.spawn(state_at(0.0f, 0.0f, index));
        }
        transcript = 1469598103934665603ull;
        sent.clear();
        for (u32 tick = 0; tick < 6u; ++tick) {
            // No ack: every entity stays a spawn candidate, so the rotation is
            // observable through the selected id list.
            const auto chunks = server.build_snapshot(kClient, tick);
            CHECK(server.bytes_sent_this_tick(kClient) <= 200u);
            const std::vector<NetId> ids = server.last_sent_ids(kClient);
            CHECK(ids.size() == 2u); // two 59-byte records + headers fit, three do not
            sent.push_back(ids);
            for (const std::vector<u8>& chunk : chunks) {
                for (const u8 byte : chunk) {
                    transcript ^= byte;
                    transcript *= 1099511628211ull;
                }
            }
        }
    };

    std::vector<std::vector<NetId>> first_sent;
    std::vector<std::vector<NetId>> second_sent;
    u64 first_transcript = 0;
    u64 second_transcript = 0;
    run(first_sent, first_transcript, ReplicationScheduleSettings{});
    run(second_sent, second_transcript, ReplicationScheduleSettings{});

    REQUIRE(first_sent.size() == 6u);
    CHECK(first_transcript == second_transcript);
    CHECK(first_sent == second_sent);
    CHECK(first_sent[0].size() == 2u);
    CHECK(first_sent[0] != first_sent[1]); // the tied head rotates
    CHECK(first_sent[1] != first_sent[2]);
    for (const std::vector<NetId>& ids : first_sent) {
        CHECK(ids.size() == 2u);
    }

    // Disabling round-robin keeps the strict score/NetId order, while the age
    // term still lifts deferred records. The run remains deterministic and
    // never exceeds the same budget.
    std::vector<std::vector<NetId>> fixed_first;
    std::vector<std::vector<NetId>> fixed_second;
    u64 fixed_transcript_first = 0;
    u64 fixed_transcript_second = 0;
    ReplicationScheduleSettings fixed;
    fixed.round_robin = false;
    run(fixed_first, fixed_transcript_first, fixed);
    run(fixed_second, fixed_transcript_second, fixed);
    REQUIRE(fixed_first.size() == 6u);
    CHECK(fixed_transcript_first == fixed_transcript_second);
    CHECK(fixed_first == fixed_second);
    for (const std::vector<NetId>& ids : fixed_first) {
        CHECK(ids.size() == 2u);
    }
}

TEST_CASE(net_bandwidth_priority_replay_is_byte_identical) {
    BandwidthSettings settings;
    settings.bytes_per_second = 6000u;
    settings.snapshot_hz = 30u;

    const auto run = [&settings](u64& transcript) {
        ReplicationServer server(kSchema);
        ReplicationClient client(kSchema);
        constexpr u32 kClient = 3u;
        server.add_client(kClient);
        server.set_bandwidth_budget(settings);
        for (u32 index = 0; index < 16u; ++index) {
            (void)server.spawn(state_at(static_cast<f32>(index), static_cast<f32>(index % 4u), index));
        }
        transcript = 1469598103934665603ull;
        for (u32 tick = 0; tick < 8u; ++tick) {
            const auto chunks = server.build_snapshot(kClient, tick);
            for (const std::vector<u8>& chunk : chunks) {
                for (const u8 byte : chunk) {
                    transcript ^= byte;
                    transcript *= 1099511628211ull;
                }
                u32 applied = 0;
                if (client.receive_snapshot(chunk, applied)) {
                    server.acknowledge(kClient, applied);
                }
            }
        }
        return client.entity_count();
    };

    u64 first = 0;
    u64 second = 0;
    const usize first_count = run(first);
    const usize second_count = run(second);
    CHECK(first_count == 16u);
    CHECK(second_count == 16u);
    CHECK(first == second);
}


// (DownlinkBandwidthAllocatorSubsystem.cpp): when the allocator stops
// enforcing mid-match, observers get exactly one final false notification so
// they can drop any rate limit they took from an earlier allotment.

TEST_CASE(net_bandwidth_enforcement_observer_disable_notifies_once) {
    EnforcementLog log;
    BandwidthBudget budget(enforced_settings());
    budget.set_enforcement_observer(&record_enforcement, &log);
    REQUIRE(budget.enforcement_observer() == &record_enforcement);

    budget.notify_if_needed(1u, 192.0);
    REQUIRE(log.events.size() == 1u);
    CHECK(log.events[0].client_id == 1u);
    CHECK(log.events[0].enforcing);
    CHECK_NEAR(log.events[0].kbps, 192.0, 0.001);

    // A changed allotment while enforcing is pushed as well.
    budget.notify_if_needed(1u, 96.0);
    REQUIRE(log.events.size() == 2u);
    CHECK(log.events[1].enforcing);
    CHECK_NEAR(log.events[1].kbps, 96.0, 0.001);

    // Enforcement stops mid-match. That pass still delivers an allotment, so
    // the observer sees exactly one final notification with enforcing == false.
    budget.notify_if_needed(1u, 96.0, false);
    REQUIRE(log.events.size() == 3u);
    CHECK(log.events[2].client_id == 1u);
    CHECK(!log.events[2].enforcing);
    CHECK_NEAR(log.events[2].kbps, 96.0, 0.001);
}

TEST_CASE(net_bandwidth_enforcement_observer_silent_while_disabled) {
    EnforcementLog log;
    BandwidthBudget budget(unlimited_settings());
    budget.set_enforcement_observer(&record_enforcement, &log);

    // Fresh client gets its initial (false) push; after that, steady disabled
    // passes with an unchanged allotment must stay silent.
    budget.notify_if_needed(1u, 96.0);
    REQUIRE(log.events.size() == 1u);
    CHECK(!log.events[0].enforcing);

    for (u32 pass = 0; pass < 4u; ++pass) {
        budget.notify_if_needed(1u, 96.0);
    }
    CHECK(log.events.size() == 1u);

    // Even a changed allotment stays silent: with no enforcement there is no
    // limit to update, only a limit to drop (already delivered above).
    budget.notify_if_needed(1u, 48.0);
    CHECK(log.events.size() == 1u);
}

TEST_CASE(net_bandwidth_enforcement_observer_reenable_same_value_pushes) {
    EnforcementLog log;
    BandwidthBudget budget(enforced_settings());
    budget.set_enforcement_observer(&record_enforcement, &log);

    budget.notify_if_needed(3u, 192.0);
    REQUIRE(log.events.size() == 1u);
    CHECK(log.events[0].enforcing);

    budget.notify_if_needed(3u, 192.0, false);
    REQUIRE(log.events.size() == 2u);
    CHECK(!log.events[1].enforcing);

    // Re-enable with the very same allotment: one push, not zero.
    budget.notify_if_needed(3u, 192.0, true);
    REQUIRE(log.events.size() == 3u);
    CHECK(log.events[2].enforcing);
    CHECK_NEAR(log.events[2].kbps, 192.0, 0.001);

    // The configure-reset path must also re-push identical settings.
    budget.configure(enforced_settings());
    budget.notify_if_needed(3u, 192.0);
    REQUIRE(log.events.size() == 4u);
    CHECK(log.events[3].enforcing);
}

TEST_CASE(net_bandwidth_enforcement_observer_early_out_retries_transition) {
    EnforcementLog log;
    BandwidthBudget budget(enforced_settings());
    budget.set_enforcement_observer(&record_enforcement, &log);

    budget.notify_if_needed(7u, 192.0, true);
    REQUIRE(log.events.size() == 1u);
    CHECK(log.events[0].enforcing);

    // Enforcement turns off, but these passes deliver no budget. The
    // transition is detected (force flag set) yet nothing is consumed.
    budget.notify_if_needed(7u, 0.0, false);
    CHECK(log.events.size() == 1u);
    budget.notify_if_needed(7u, -1.0, false);
    CHECK(log.events.size() == 1u);

    // The next pass that delivers a budget retries and drops the limit once.
    budget.notify_if_needed(7u, 192.0, false);
    REQUIRE(log.events.size() == 2u);
    CHECK(!log.events[1].enforcing);

    budget.notify_if_needed(7u, 192.0, false);
    CHECK(log.events.size() == 2u);
}

TEST_CASE(net_bandwidth_enforcement_observer_reset_rearms) {
    EnforcementLog log;
    BandwidthBudget budget(enforced_settings());
    budget.set_enforcement_observer(&record_enforcement, &log);

    budget.notify_if_needed(2u, 192.0);
    REQUIRE(log.events.size() == 1u);

    // configure() with identical settings still re-arms the push, and an
    // early-out pass first must not consume it.
    budget.configure(enforced_settings());
    budget.notify_if_needed(2u, 0.0);
    CHECK(log.events.size() == 1u);
    budget.notify_if_needed(2u, 192.0);
    REQUIRE(log.events.size() == 2u);
    CHECK(log.events[1].enforcing);

    // remove_client() resets only that client's transition state.
    budget.remove_client(2u);
    budget.notify_if_needed(2u, 0.0);
    CHECK(log.events.size() == 2u);
    budget.notify_if_needed(2u, 192.0);
    REQUIRE(log.events.size() == 3u);
    CHECK(log.events[2].enforcing);
}

TEST_CASE(net_bandwidth_enforcement_observer_per_client_independent) {
    EnforcementLog log;
    BandwidthBudget budget(enforced_settings());
    budget.set_enforcement_observer(&record_enforcement, &log);

    budget.notify_if_needed(10u, 192.0);
    budget.notify_if_needed(11u, 96.0);
    REQUIRE(log.events.size() == 2u);
    CHECK(log.events[0].client_id == 10u);
    CHECK(log.events[1].client_id == 11u);
    CHECK_NEAR(log.events[1].kbps, 96.0, 0.001);

    // Enforcement turns off for client 10 only.
    budget.notify_if_needed(10u, 96.0, false);
    REQUIRE(log.events.size() == 3u);
    CHECK(log.events[2].client_id == 10u);
    CHECK(!log.events[2].enforcing);

    // Client 11's recorded enforcing state is untouched.
    budget.notify_if_needed(11u, 96.0, true);
    CHECK(log.events.size() == 3u);

    // Removing client 10 does not disturb client 11, and a re-added client 10
    // gets its own fresh push.
    budget.remove_client(10u);
    budget.notify_if_needed(11u, 96.0, true);
    CHECK(log.events.size() == 3u);
    budget.notify_if_needed(10u, 192.0);
    REQUIRE(log.events.size() == 4u);
    CHECK(log.events[3].client_id == 10u);
    CHECK(log.events[3].enforcing);
}

// ---- port: distribution proportions ----------------------
// not copied code. Two Whale deviations are exercised
// below: kbps comes from bytes_per_second * 8 / 1000 (no cvar presets), and the
// state-change latch is a plain bool (single-threaded). snapshot_hz is set to 1
// in the cap assertions so bytes_per_tick() equals the effective cap directly.

TEST_CASE(net_bandwidth_distribution_two_proportions) {
    BandwidthSettings settings;
    settings.bytes_per_second = 1000u;
    settings.snapshot_hz = 1u;
    settings.gameplay_proportion = 0.25;
    settings.idle_proportion = 0.9;
    CHECK(settings.cap_for(false) == 250u);
    CHECK(settings.cap_for(true) == 900u);

    ReplicationServer server(kSchema);
    server.set_bandwidth_budget(settings);
    CHECK(server.applied_bandwidth_cap() == 250u); // Gameplay is the default
    server.add_client(1u);
    (void)server.build_snapshot(1u, 0u);
    CHECK(server.applied_bandwidth_cap() == 250u);

    server.set_distribution_gameplay_state(ReplicationServer::DistributionState::IdleGameplay);
    CHECK(server.applied_bandwidth_cap() == 900u);
    (void)server.build_snapshot(1u, 1u);
    CHECK(server.applied_bandwidth_cap() == 900u);

    // Returning to gameplay restores the first proportion.
    server.set_distribution_gameplay_state(ReplicationServer::DistributionState::Gameplay);
    CHECK(server.applied_bandwidth_cap() == 250u);
    CHECK(server.distribution_gameplay_state() == ReplicationServer::DistributionState::Gameplay);
}

TEST_CASE(net_bandwidth_distribution_negative_idle_falls_back) {
    BandwidthSettings settings;
    settings.bytes_per_second = 1000u;
    settings.snapshot_hz = 1u;
    settings.gameplay_proportion = 0.25;
    settings.idle_proportion = -0.1; // negative sentinel: idle override off
    CHECK(settings.cap_for(true) == 250u);

    ReplicationServer server(kSchema);
    server.set_bandwidth_budget(settings);
    server.set_distribution_gameplay_state(ReplicationServer::DistributionState::IdleGameplay);
    CHECK(server.applied_bandwidth_cap() == 250u);
    CHECK(server.distribution_gameplay_state() == ReplicationServer::DistributionState::IdleGameplay);

    // The negative value is retained verbatim in settings (no silent rewrite).
    CHECK_NEAR(server.bandwidth_settings().idle_proportion, -0.1, 0.0001);
}

TEST_CASE(net_bandwidth_distribution_clamps_and_non_finite_fallback) {
    BandwidthSettings settings;
    settings.bytes_per_second = 1000u;
    settings.snapshot_hz = 1u;
    settings.gameplay_proportion = 0.25;
    settings.idle_proportion = 1.5; // clamped to 1.0 -> 1000 B/s
    CHECK(settings.cap_for(true) == 1000u);

    settings.idle_proportion = 0.9;
    settings.gameplay_proportion = -0.5; // clamped to 0.0
    CHECK(settings.cap_for(false) == 0u);

    // Non-finite values fall back to the legacy defaults: gameplay -> 1.0,
    // idle -> -1 sentinel (so the gameplay proportion is used instead).
    const f64 nan = std::numeric_limits<f64>::quiet_NaN();
    settings.gameplay_proportion = nan;
    settings.idle_proportion = nan;
    CHECK(settings.cap_for(false) == 1000u);
    CHECK(settings.cap_for(true) == 1000u);

    // +inf is non-finite too: idle falls back to the sentinel and gameplay wins.
    settings.gameplay_proportion = 0.25;
    settings.idle_proportion = std::numeric_limits<f64>::infinity();
    CHECK(settings.cap_for(true) == 250u);

    // End-to-end: a clamped-zero proportion yields a zero cap. Whale's
    // bytes_per_second == 0 is the unlimited sentinel, so this is the one
    // documented runtime deviation (no zero-byte enforcement).
    settings.gameplay_proportion = -0.5;
    settings.idle_proportion = -1.0;
    ReplicationServer server(kSchema);
    server.set_bandwidth_budget(settings);
    CHECK(server.applied_bandwidth_cap() == 0u);
    CHECK(server.bandwidth_settings().bytes_per_second == 0u);
    server.add_client(2u);
    (void)server.build_snapshot(2u, 0u);
    CHECK(server.applied_bandwidth_cap() == 0u);
}

TEST_CASE(net_bandwidth_distribution_state_change_forces_one_push) {
    BandwidthSettings settings;
    settings.bytes_per_second = 1000u; // 8.0 kbps at proportion 1.0
    settings.snapshot_hz = 1u;
    settings.gameplay_proportion = 0.25; // 250 B/s -> 2.0 kbps
    settings.idle_proportion = 0.9;      // 900 B/s -> 7.2 kbps

    EnforcementLog log;
    ReplicationServer server(kSchema);
    server.set_bandwidth_budget(settings);
    server.set_bandwidth_enforcement_observer(&record_enforcement, &log);
    REQUIRE(server.bandwidth_enforcement_observer() == &record_enforcement);
    server.add_client(4u);

    (void)server.build_snapshot(4u, 0u);
    REQUIRE(log.events.size() == 1u); // initial forced allotment
    CHECK(log.events[0].client_id == 4u);
    CHECK(log.events[0].enforcing);
    CHECK_NEAR(log.events[0].kbps, 2.0, 0.001);

    log.events.clear();
    server.set_distribution_gameplay_state(ReplicationServer::DistributionState::IdleGameplay);
    CHECK(server.applied_bandwidth_cap() == 900u);
    (void)server.build_snapshot(4u, 1u);
    // The state latch forced exactly one push of the recomputed allotment.
    REQUIRE(log.events.size() == 1u);
    CHECK(log.events[0].client_id == 4u);
    CHECK(log.events[0].enforcing);
    CHECK_NEAR(log.events[0].kbps, 7.2, 0.001);

    // An identical state change does not set the latch: no extra event.
    server.set_distribution_gameplay_state(ReplicationServer::DistributionState::IdleGameplay);
    (void)server.build_snapshot(4u, 2u);
    CHECK(log.events.size() == 1u);
}

TEST_CASE(net_bandwidth_distribution_default_off_matches_legacy) {
    BandwidthSettings legacy;
    legacy.bytes_per_second = 6000u;
    legacy.snapshot_hz = 30u;
    BandwidthSettings with_sentinel = legacy;
    with_sentinel.gameplay_proportion = 1.0;
    with_sentinel.idle_proportion = -1.0; // explicit legacy/off sentinel

    const auto run = [](const BandwidthSettings& settings, EnforcementLog& log,
                        std::vector<u32>& per_tick, u64& transcript) {
        ReplicationServer server(kSchema);
        server.set_bandwidth_budget(settings);
        server.set_bandwidth_enforcement_observer(&record_enforcement, &log);
        server.add_client(6u);
        for (u32 index = 0; index < 6u; ++index) {
            (void)server.spawn(state_at(static_cast<f32>(index), 0.0f, index));
        }
        transcript = 1469598103934665603ull;
        per_tick.clear();
        for (u32 tick = 0; tick < 6u; ++tick) {
            const auto chunks = server.build_snapshot(6u, tick);
            per_tick.push_back(server.bytes_sent_this_tick(6u));
            for (const std::vector<u8>& chunk : chunks) {
                for (const u8 byte : chunk) {
                    transcript ^= byte;
                    transcript *= 1099511628211ull;
                }
            }
        }
        return server.applied_bandwidth_cap();
    };

    EnforcementLog legacy_log;
    EnforcementLog sentinel_log;
    std::vector<u32> legacy_ticks;
    std::vector<u32> sentinel_ticks;
    u64 legacy_transcript = 0;
    u64 sentinel_transcript = 0;
    const u32 legacy_cap = run(legacy, legacy_log, legacy_ticks, legacy_transcript);
    const u32 sentinel_cap = run(with_sentinel, sentinel_log, sentinel_ticks, sentinel_transcript);

    CHECK(legacy_cap == sentinel_cap);
    CHECK(legacy_ticks == sentinel_ticks);
    CHECK(legacy_transcript == sentinel_transcript);
    CHECK(legacy_log.events.size() == sentinel_log.events.size());
    REQUIRE(legacy_log.events.size() == 1u);
    REQUIRE(sentinel_log.events.size() == 1u);
    CHECK_NEAR(legacy_log.events[0].kbps, sentinel_log.events[0].kbps, 0.0001);
}

TEST_CASE(net_bandwidth_distribution_isolated_between_servers) {
    BandwidthSettings settings;
    settings.bytes_per_second = 1000u;
    settings.snapshot_hz = 1u;
    settings.gameplay_proportion = 0.25; // 2.0 kbps
    settings.idle_proportion = 0.9;      // 7.2 kbps

    EnforcementLog log;
    ReplicationServer gameplay_server(kSchema);
    ReplicationServer idle_server(kSchema);
    gameplay_server.set_bandwidth_budget(settings);
    idle_server.set_bandwidth_budget(settings);
    gameplay_server.set_bandwidth_enforcement_observer(&record_enforcement, &log);
    idle_server.set_bandwidth_enforcement_observer(&record_enforcement, &log);
    gameplay_server.add_client(10u);
    idle_server.add_client(11u);
    idle_server.set_distribution_gameplay_state(ReplicationServer::DistributionState::IdleGameplay);

    CHECK(gameplay_server.applied_bandwidth_cap() == 250u);
    CHECK(idle_server.applied_bandwidth_cap() == 900u);

    (void)gameplay_server.build_snapshot(10u, 0u);
    (void)idle_server.build_snapshot(11u, 0u);
    REQUIRE(log.events.size() == 2u);
    CHECK(log.events[0].client_id == 10u);
    CHECK_NEAR(log.events[0].kbps, 2.0, 0.001);
    CHECK(log.events[1].client_id == 11u);
    CHECK_NEAR(log.events[1].kbps, 7.2, 0.001);

    // Flipping only one server leaves the other's state and observer history
    // alone, and its steady tick produces no extra event.
    gameplay_server.set_distribution_gameplay_state(ReplicationServer::DistributionState::IdleGameplay);
    CHECK(gameplay_server.applied_bandwidth_cap() == 900u);
    CHECK(idle_server.applied_bandwidth_cap() == 900u);
    CHECK(idle_server.distribution_gameplay_state() == ReplicationServer::DistributionState::IdleGameplay);
    (void)idle_server.build_snapshot(11u, 1u);
    CHECK(log.events.size() == 2u);
}
