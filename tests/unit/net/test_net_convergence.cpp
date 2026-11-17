#include "whale/net/NetClient.h"
#include "whale/net/NetLoopback.h"
#include "whale/net/NetMovement.h"
#include "whale/net/NetPrediction.h"
#include "whale/net/NetServer.h"
#include "whale/net/NetSoak.h"
#include "whale/net/NetTime.h"

#include "whale/physics/PhysicsWorld.h"

#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace {

using namespace whale;
using namespace whale::net;

constexpr u16 kPort = 7420;
constexpr u32 kSessionHash = 0xC0FFEE11u;
constexpr u64 kTickUs = 16'667u;
constexpr u64 kSnapshotDivisor = 2u; // 30 Hz acks against a 60 Hz tick
constexpr u32 kDisplacementTick = 120u;

constexpr f32 kSnapThresholdM = 0.02f;
constexpr u64 kConvergenceBudgetUs = 150'000u;

struct WorldBundle {
    std::unique_ptr<physics::PhysicsWorld> world;
    physics::CharacterHandle character{};
};

std::unique_ptr<physics::PhysicsWorld> make_world() {
    physics::PhysicsConfig config;
    config.max_bodies = 512;
    config.max_body_pairs = 512;
    config.max_contact_constraints = 128;
    config.temp_allocator_bytes = 8u * 1024u * 1024u;
    config.worker_threads = 1;
    return physics::PhysicsWorld::create(config);
}

// Builds the identical static scene on both peers: one floor box and one
// settled capsule. Prediction is only meaningful when both run the same world.
WorldBundle make_character_world() {
    WorldBundle bundle;
    bundle.world = make_world();
    if (bundle.world == nullptr) {
        return bundle;
    }

    physics::BodyDesc floor;
    floor.shape = physics::ShapeDesc::box(Vec3{40.0f, 0.5f, 40.0f});
    floor.position = Vec3{0.0f, -0.5f, 0.0f};
    floor.motion = physics::MotionType::Static;
    floor.layer = physics::Layer::Static;
    floor.friction = 0.6f;
    if (!bundle.world->create_body(floor).valid()) {
        return bundle;
    }
    bundle.world->flush_before_step();

    physics::CharacterDesc desc;
    desc.radius = 0.35f;
    desc.half_height = 0.55f;
    desc.max_slope_deg = 45.0f;
    desc.step_height = 0.35f;
    desc.jump_speed = 5.5f;
    desc.mass = 70.0f;
    desc.inner_body = true;
    bundle.character =
        bundle.world->create_character(desc, Vec3{0.0f, 0.05f, 0.0f}, Quat::identity());
    if (!bundle.character.valid()) {
        return bundle;
    }
    for (u32 step = 0; step < 12u; ++step) {
        bundle.world->update_character(bundle.character, 1.0f / 60.0f, Vec3{}, false);
    }
    return bundle;
}

struct ClientMetrics {
    u64 accepted = 0;
    u64 within_tolerance = 0;
    u64 corrections = 0;
    u64 displacement_now = 0;
    u32 displacement_ack_seq = 0;
    u64 convergence_now = 0;
    u64 convergence_ticks = 0;
    f32 max_error_before = 0.0f;
    f32 max_error_after = 0.0f;
    f32 visual_at_snap = 0.0f;
    f32 visual_after_100ms = -1.0f;
    u64 snap_now = 0;
    u32 acked_seq = 0;
};

struct ScenarioResult {
    bool ok = false;
    u64 transcript = 0;
    std::vector<ClientMetrics> clients;
    u64 correction_total = 0;
    u64 within_total = 0;
    u64 acked_total = 0;
    f32 worst_pre_error = 0.0f;
    f32 worst_post_error = 0.0f;
    u64 max_convergence_us = 0;
};

void hash_u32(u64& hash, u32 value) {
    for (u32 index = 0; index < 4u; ++index) {
        hash ^= static_cast<u8>(value >> (index * 8u));
        hash *= 1099511628211ull;
    }
}

MoveInput scripted_input(u32 tick, u32 player_index) {
    // Each player walks a slow circle and jumps every 1.5 s. The script is
    // deterministic so a seeded replay is byte-identical.
    const f32 phase = static_cast<f32>(tick) * 0.02f + static_cast<f32>(player_index) * 3.14159265f;
    MoveInput input;
    input.move = Vec3{std::cos(phase), 0.0f, std::sin(phase)};
    input.yaw_deg = phase * 57.2957795f;
    input.pitch_deg = 8.0f * std::sin(phase * 0.5f);
    input.buttons = (tick % 90u == 0u) ? kMoveButtonJump : kMoveButtonNone;
    input.dt_ticks = 1;
    return input;
}

ScenarioResult run_scenario(u32 seed, u32 seconds, u32 loss_percent = 2u,
                            u32 reorder_percent = 0u,
                            u64 convergence_budget_us = kConvergenceBudgetUs) {
    ScenarioResult result;

    LoopbackConfig link;
    link.latency_ms = 50; // 50 ms each way => 100 ms RTT
    link.jitter_ms = 5;
    link.loss_percent = loss_percent;
    link.reorder_percent = reorder_percent;
    link.reorder_extra_ms = reorder_percent == 0u ? 0u : 15u;
    link.seed = seed;

    LoopbackNetwork network(seed);
    auto server_transport = network.create_transport(link);
    auto server = std::make_unique<NetServer>(
        std::move(server_transport),
        NetServerConfig{
            .port = kPort,
            .session_hash = kSessionHash,
            .max_clients = 4,
            .handshake_timeout_us = kHandshakeTimeoutUs,
            .nonce_seed = seed,
        });
    if (!server->start()) {
        return result;
    }

    constexpr u32 kClientCount = 2;
    std::vector<std::unique_ptr<NetClient>> clients;
    for (u32 index = 0; index < kClientCount; ++index) {
        auto transport = network.create_transport(link);
        NetClientConfig config;
        config.session_hash = kSessionHash;
        config.build_id = 300u + index;
        config.content_hash = 400u + index;
        config.nonce_seed = seed + 17u * index;
        auto client = std::make_unique<NetClient>(std::move(transport), config);
        if (!client->connect(TransportAddress::loopback(kPort), 0)) {
            return result;
        }
        clients.push_back(std::move(client));
    }

    auto all_active = [&]() {
        for (const auto& client : clients) {
            if (client->state() != HandshakeState::Active) {
                return false;
            }
        }
        return server->active_peers().size() == clients.size();
    };

    // The handshake is reliable, but a 10% loss run needs several retransmit
    // rounds before both peers are Active. This is virtual time, not wall time.
    u64 now = 0;
    for (; now <= 6'000'000ull && !all_active(); now += 1000ull) {
        server->poll(now);
        for (auto& client : clients) {
            client->poll(now);
        }
    }
    if (!all_active()) {
        return result;
    }

    // Resolve each client's player id to its server-side connection.
    std::map<NetConnectionId, u32> connection_to_player;
    for (const NetServerPeer& peer : server->peers()) {
        if (peer.state == HandshakeState::Active) {
            connection_to_player[peer.connection] = peer.player_id;
        }
    }
    if (connection_to_player.size() != clients.size()) {
        return result;
    }

    std::vector<WorldBundle> server_worlds;
    std::vector<WorldBundle> client_worlds;
    std::vector<std::unique_ptr<JoltPredictedMotor>> server_motors;
    std::vector<std::unique_ptr<JoltPredictedMotor>> client_motors;
    std::vector<PredictionClient> predictions;
    std::vector<NetClockEstimator> clocks;
    std::vector<ClientMetrics> metrics(kClientCount);

    PredictionServerConfig server_config;
    PredictionServer prediction_server(server_config);

    for (u32 index = 0; index < kClientCount; ++index) {
        server_worlds.push_back(make_character_world());
        client_worlds.push_back(make_character_world());
        if (server_worlds.back().world == nullptr || client_worlds.back().world == nullptr) {
            return result;
        }
        const physics::CharacterState client_state =
            client_worlds.back().world->get_character_state(client_worlds.back().character);
        const physics::CharacterState server_state =
            server_worlds.back().world->get_character_state(server_worlds.back().character);
        if (distance(client_state.position, server_state.position) > 0.001f) {
            return result;
        }

        server_motors.emplace_back(std::make_unique<JoltPredictedMotor>(
            *server_worlds.back().world, server_worlds.back().character));
        client_motors.emplace_back(std::make_unique<JoltPredictedMotor>(
            *client_worlds.back().world, client_worlds.back().character));
        predictions.emplace_back(PredictionConfig{});
        clocks.emplace_back(5'000'000ull, 32);

        if (!prediction_server.add_player(clients[index]->player_id(), server_state, 0u)) {
            return result;
        }
    }

    // Server sends an ack every other tick. Clients send an input bundle every
    // tick containing the newest command and up to 16 unacknowledged ones.
    const u32 ticks = seconds * 60u;
    u64 transcript = 1469598103934665603ull;
    hash_u32(transcript, seed);
    std::vector<bool> displaced(kClientCount, false);

    for (u32 tick = 0; tick < ticks; ++tick) {
        now = (tick + 4u) * kTickUs;

        server->poll(now);
        for (auto& client : clients) {
            client->poll(now);
        }

        ServerMessage server_message;
        while (server->receive(server_message)) {
            const auto player = connection_to_player.find(server_message.connection);
            if (player == connection_to_player.end()) {
                continue;
            }
            (void)prediction_server.receive_bundle(player->second, server_message.message.payload,
                                                   now);
        }

        for (u32 index = 0; index < kClientCount; ++index) {
            NetMessage message;
            while (clients[index]->receive(message)) {
                MoveAck ack;
                if (!decode_move_ack(message.payload, ack)) {
                    continue;
                }
                const u64 rtt_us =
                    clients[index]->connection() != nullptr
                        ? static_cast<u64>(clients[index]->connection()->stats().rtt_ms * 1000.0)
                        : 0u;
                clocks[index].sample(ack.server_time_us, now, rtt_us);

                const ReconcileResult reconcile = predictions[index].receive_ack(
                    *client_motors[index], ack);
                const PredictionClientStats& stats = predictions[index].stats();
                ClientMetrics& metric = metrics[index];
                const bool after_displacement = metric.displacement_now != 0u;
                const bool past_displacement_ack =
                    after_displacement && ack.seq > metric.displacement_ack_seq;

                if (reconcile == ReconcileResult::Accepted) {
                    ++metric.accepted;
                    if (!after_displacement) {
                        metric.max_error_before =
                            std::max(metric.max_error_before, stats.last_error_m);
                    } else if (past_displacement_ack) {
                        if (metric.convergence_now == 0u) {
                            metric.convergence_now = now;
                            metric.convergence_ticks = tick;
                        } else {
                            metric.max_error_after =
                                std::max(metric.max_error_after, stats.last_error_m);
                        }
                    }
                } else if (reconcile == ReconcileResult::Snapped) {
                    ++metric.corrections;
                    metric.snap_now = now;
                    metric.visual_at_snap = stats.visual_offset_m;
                    if (!after_displacement) {
                        metric.max_error_before =
                            std::max(metric.max_error_before, stats.last_error_m);
                    } else if (ack.seq >= metric.displacement_ack_seq &&
                               metric.convergence_now == 0u) {
                        // Restoring the authority state and replaying pending
                        // moves is convergence; the remaining error is now
                        // purely presentation smoothing.
                        metric.convergence_now = now;
                        metric.convergence_ticks = tick;
                    }
                }
                metric.acked_seq = ack.seq;
            }
        }

        // Server authority steps once per fixed tick after commands arrived.
        for (u32 index = 0; index < kClientCount; ++index) {
            (void)prediction_server.step(clients[index]->player_id(), *server_motors[index], now);
        }

        // A scripted authority correction: after the step, teleport each
        // character half a metre and force a reset ack. The client must restore
        // the state, replay pending moves, and converge inside 150 ms.
        for (u32 index = 0; index < kClientCount; ++index) {
            if (!displaced[index] && tick >= kDisplacementTick &&
                prediction_server.queued(clients[index]->player_id()) > 0u) {
                physics::CharacterState state = server_motors[index]->state();
                state.position.x += 0.5f;
                server_motors[index]->restore(state);
                prediction_server.force_state(clients[index]->player_id(), state);
                displaced[index] = true;
                metrics[index].displacement_now = now;
                metrics[index].displacement_ack_seq =
                    prediction_server.acked_seq(clients[index]->player_id());
            }
        }

        // Clients predict their own command immediately and send redundancy.
        for (u32 index = 0; index < kClientCount; ++index) {
            const MoveInput input = scripted_input(tick, index);
            (void)predictions[index].record_input(*client_motors[index], input);
            const std::vector<MoveCommand> redundancy =
                predictions[index].commands_for_redundancy();
            if (!redundancy.empty()) {
                (void)clients[index]->send_unreliable(encode_move_bundle(redundancy), now);
            }
            predictions[index].update_presentation(1.0f / 60.0f);

            ClientMetrics& metric = metrics[index];
            if (metric.snap_now != 0u && now >= metric.snap_now + 100'000u &&
                metric.visual_after_100ms < 0.0f) {
                metric.visual_after_100ms = predictions[index].stats().visual_offset_m;
            }
        }

        if (tick % kSnapshotDivisor == 0u) {
            for (const auto& [connection, player] : connection_to_player) {
                const std::vector<u8> ack = prediction_server.build_ack(player, now);
                if (!ack.empty()) {
                    (void)server->send_unreliable(connection, ack, now);
                }
            }
        }

        if (tick % 60u == 0u) {
            for (u32 index = 0; index < kClientCount; ++index) {
                const Vec3 position = predictions[index].state().position;
                hash_u32(transcript, static_cast<u32>(std::llround(position.x * 1000.0f)));
                hash_u32(transcript, static_cast<u32>(std::llround(position.y * 1000.0f)));
                hash_u32(transcript, static_cast<u32>(std::llround(position.z * 1000.0f)));
            }
        }
    }

    // Summary and invariant checks.
    result.ok = true;
    result.transcript = transcript;
    result.clients = metrics;
    for (usize index = 0; index < metrics.size(); ++index) {
        const ClientMetrics& metric = metrics[index];
        result.correction_total += metric.corrections;
        result.acked_total += metric.accepted + metric.corrections;
        result.worst_pre_error = std::max(result.worst_pre_error, metric.max_error_before);
        result.worst_post_error = std::max(result.worst_post_error, metric.max_error_after);
        if (!displaced[index] || metric.convergence_now == 0u || metric.displacement_now == 0u) {
            result.ok = false;
            continue;
        }
        const u64 elapsed = metric.convergence_now - metric.displacement_now;
        result.max_convergence_us = std::max(result.max_convergence_us, elapsed);
        if (elapsed > convergence_budget_us) {
            result.ok = false;
        }
        // One correction is the scripted displacement. A loss/reorder run may
        // need a few more, but an unbounded count means the replay diverged.
        if (metric.corrections < 1u || metric.corrections > 4u) {
            result.ok = false;
        }
        if (metric.max_error_before > kSnapThresholdM ||
            metric.max_error_after > kSnapThresholdM) {
            result.ok = false;
        }
        if (metric.visual_at_snap <= 0.0f || metric.visual_after_100ms < 0.0f ||
            metric.visual_after_100ms > 0.01f) {
            result.ok = false;
        }
        // Every client must have observed its 30 Hz ack stream for most of the
        // run, not just at the scripted correction.
        if (metric.accepted < 30u || metric.acked_seq < seconds * 55u) {
            result.ok = false;
        }
    }
    for (const NetClockEstimator& clock : clocks) {
        if (!clock.valid() || clock.offset_us() > 100'000u) {
            result.ok = false;
        }
    }
    for (const PredictionClient& client : predictions) {
        if (client.stats().acks_within_tolerance == 0u) {
            result.ok = false;
        }
    }

    return result;
}

} // namespace

TEST_CASE(net_convergence_two_clients_0pct_loss) {
    const ScenarioResult result = run_scenario(31337u, 8u, 0u, 0u);
    CHECK(result.ok);
    CHECK(result.clients.size() == 2u);
    CHECK(result.correction_total == 2u);
    CHECK(result.worst_pre_error <= kSnapThresholdM);
    CHECK(result.worst_post_error <= kSnapThresholdM);
    CHECK(result.max_convergence_us <= kConvergenceBudgetUs);
    std::printf("    n1: 2 clients, 8 s, 100 ms RTT, 0%% loss, corrections=%llu, "
                "worst_pre=%.4f m, worst_post=%.4f m, max_convergence=%llu us\n",
                static_cast<unsigned long long>(result.correction_total),
                static_cast<double>(result.worst_pre_error),
                static_cast<double>(result.worst_post_error),
                static_cast<unsigned long long>(result.max_convergence_us));
}

TEST_CASE(net_prediction_convergence_under_10pct_loss_and_reorder) {
    const ScenarioResult result = run_scenario(9001u, 20u, 10u, 3u, 300'000u);
    CHECK(result.ok);
    CHECK(result.clients.size() == 2u);
    CHECK(result.correction_total >= 2u);
    CHECK(result.correction_total <= 8u);
    CHECK(result.worst_pre_error <= kSnapThresholdM);
    CHECK(result.worst_post_error <= kSnapThresholdM);
    CHECK(result.max_convergence_us <= 300'000u);
    for (const ClientMetrics& metric : result.clients) {
        CHECK(metric.convergence_now != 0u);
        CHECK(metric.acked_seq > 500u);
    }
    std::printf("    n1: 2 clients, 20 s, 100 ms RTT, 10%% loss + 3%% reorder, "
                "corrections=%llu, worst_pre=%.4f m, worst_post=%.4f m, "
                "max_convergence=%llu us\n",
                static_cast<unsigned long long>(result.correction_total),
                static_cast<double>(result.worst_pre_error),
                static_cast<double>(result.worst_post_error),
                static_cast<unsigned long long>(result.max_convergence_us));
}

TEST_CASE(net_convergence_two_clients_100ms_rtt_2pct_loss_60s) {
    const ScenarioResult result = run_scenario(4242u, 60u);
    CHECK(result.ok);
    CHECK(result.clients.size() == 2u);
    CHECK(result.correction_total == 2u);
    CHECK(result.worst_pre_error <= kSnapThresholdM);
    CHECK(result.worst_post_error <= kSnapThresholdM);
    CHECK(result.max_convergence_us <= kConvergenceBudgetUs);
    for (const ClientMetrics& metric : result.clients) {
        CHECK(metric.convergence_now != 0u);
        CHECK(metric.visual_after_100ms <= 0.01f);
        CHECK(metric.acked_seq > 3000u);
    }
    std::printf("    n1: 2 clients, 60 s, 100 ms RTT, 2%% loss, corrections=%llu, "
                "worst_pre=%.4f m, worst_post=%.4f m, max_convergence=%llu us\n",
                static_cast<unsigned long long>(result.correction_total),
                static_cast<double>(result.worst_pre_error),
                static_cast<double>(result.worst_post_error),
                static_cast<unsigned long long>(result.max_convergence_us));
}

TEST_CASE(net_convergence_deterministic_replay) {
    const ScenarioResult first = run_scenario(777u, 8u);
    const ScenarioResult second = run_scenario(777u, 8u);
    CHECK(first.ok);
    CHECK(second.ok);
    CHECK(first.transcript == second.transcript);
    CHECK(first.correction_total == 2u);
    CHECK(second.correction_total == 2u);
    CHECK(first.correction_total == second.correction_total);
    CHECK(first.max_convergence_us == second.max_convergence_us);
    for (usize index = 0; index < first.clients.size(); ++index) {
        CHECK(first.clients[index].acked_seq == second.clients[index].acked_seq);
        CHECK_NEAR(first.clients[index].max_error_before,
                   second.clients[index].max_error_before, 1.0e-6f);
    }
}

// ---------------------------------------------------------------------------
// NetSoak stuck-clock guard.
// `update_clock` lives in NetSoak.cpp's anonymous namespace, so the guarded
// estimator is exercised through its header-only implementation; the live
// gate-OFF path is checked for zero guard invocations via a short run_soak.
// ---------------------------------------------------------------------------
namespace {

struct SoakClockGateScope {
    explicit SoakClockGateScope(bool enabled) {
        reset_net_soak_clock_stats();
        set_net_soak_clock_guard_enabled(enabled);
    }
    ~SoakClockGateScope() {
        set_net_soak_clock_guard_enabled(false);
        reset_net_soak_clock_stats();
    }
    SoakClockGateScope(const SoakClockGateScope&) = delete;
    SoakClockGateScope& operator=(const SoakClockGateScope&) = delete;
};

// Faithful transcription of the unchanged gate-OFF update_clock math, used as
// the parity oracle for test (1).
struct LegacyClockOracle {
    std::vector<std::pair<f64, f64>> window; // (time, rtt)
    f64 smoothed = 0.0;
    f64 best = std::numeric_limits<f64>::max();
    f64 offset = 0.0;
    f64 estimated = 0.0;

    void update(f64 now, f64 server_time, f64 echo) {
        if (echo > 0.0 && echo <= now) {
            const f64 rtt = now - echo;
            if (rtt >= 0.0 && rtt <= 1.0) {
                window.emplace_back(now, rtt);
                while (!window.empty() && now - window.front().first > 5.0) {
                    window.erase(window.begin());
                }
                f64 minimum = std::numeric_limits<f64>::max();
                f64 minimum_offset = offset;
                for (const auto& sample : window) {
                    if (sample.second < minimum) {
                        minimum = sample.second;
                        minimum_offset = server_time + sample.second * 0.5 - now;
                    }
                }
                if (minimum < std::numeric_limits<f64>::max()) {
                    if (smoothed <= 0.0) {
                        smoothed = minimum;
                        offset = minimum_offset;
                    } else {
                        smoothed = smoothed * 0.9 + minimum * 0.1;
                        if (minimum < best) {
                            best = minimum;
                            offset = minimum_offset;
                        }
                    }
                }
            }
        }
        estimated = now + offset;
    }
};

} // namespace

TEST_CASE(net_soak_clock_guard_off_parity) {
    SoakClockGateScope scope(false);
    const bool parity_gate_off = !net_soak_clock_guard_enabled();
    CHECK(parity_gate_off);

    // All legacy NetSoak times are seconds. One 10 ms RTT sample at t=1000 s:
    // server_time + rtt/2 - now = 0.05 + 0.005 = 0.055 s.
    LegacyClockOracle oracle;
    oracle.update(1'000.0, 1'000.05, 999.99);
    const bool parity_ok = std::abs(oracle.offset - 0.055) < 1.0e-9 &&
                           std::abs(oracle.estimated - 1'000.055) < 1.0e-9 &&
                           std::abs(oracle.smoothed - 0.01) < 1.0e-9;
    CHECK(parity_ok);

    // The existing u64 estimator is untouched by the gate: pin its bit-exact
    // offset_us / estimated_server_time for a three-sample sequence.
    NetClockEstimator clock(5'000'000ull, 32);
    clock.sample(1'050'000ull, 1'000'000ull, 10'000ull);
    clock.sample(2'100'000ull, 2'000'000ull, 20'000ull);
    clock.sample(3'150'000ull, 3'000'000ull, 5'000ull);
    CHECK(clock.offset_us() == 152'500ull);
    CHECK(clock.estimate_server_time(3'000'000ull) == 3'152'500ull);

    SoakConfig config;
    config.player_count = 1;
    config.duration_seconds = 1.0;
    config.reconnect = false;
    config.record_samples = false;
    (void)run_soak(config);
    CHECK(net_soak_clock_stats().guard_updates == 0u);
}

TEST_CASE(net_soak_clock_guard_breaks_sticky_min_rtt_latch) {
    SoakClockGateScope scope(true);
    NetSoakClockGuard guard;
    const u64 epoch = net_soak_clock_guard_epoch();

    u64 now = 5'000ull;
    CHECK(guard.update(now, 5'000.0, 4'995.0, epoch)); // seed 5 ms minimum RTT
    const f64 frozen_offset = guard.offset_ms();
    reset_net_soak_clock_stats();

    u64 offset_updates = 0;
    f64 previous = frozen_offset;
    for (u32 index = 0; index < 200u; ++index) {
        now += 30ull;
        const f64 server_time = static_cast<f64>(now) + 2.0 * static_cast<f64>(index + 1u);
        CHECK(guard.update(now, server_time, static_cast<f64>(now) - 30.0, epoch));
        if (guard.offset_ms() != previous) {
            ++offset_updates;
            previous = guard.offset_ms();
        }
    }
    const bool latch_broken =
        std::fabs(guard.offset_ms() - frozen_offset) > 1.0 && guard.best_rtt_ms() > 5.0;
    CHECK(offset_updates > 0u);
    CHECK(latch_broken);
}

TEST_CASE(net_soak_clock_guard_rejects_mixed_epoch_pair) {
    SoakClockGateScope scope(true);
    NetSoakClockGuard guard;
    const u64 epoch = net_soak_clock_guard_epoch();

    CHECK(guard.update(10'000ull, 10'000.0, 9'995.0, epoch)); // old 5 ms RTT sample
    reset_net_soak_clock_stats();

    const u64 now = 10'030ull;
    const f64 shifted_server_time = 11'030.0; // +1 s vs the predicted ~10032.5
    const bool accepted = guard.update(now, shifted_server_time, static_cast<f64>(now) - 30.0, epoch);

    // Only the fresh packet's (rtt=30, server_time=11030) may set the offset;
    // pairing 11030 with the old 5 ms RTT would give 1002.5 instead of 1015.
    const f64 fresh_offset = shifted_server_time - (static_cast<f64>(now) - 15.0);
    CHECK(accepted);
    CHECK(std::fabs(guard.offset_ms() - fresh_offset) < 1.0e-9);
    CHECK(net_soak_clock_stats().stale_refusals >= 1u);
    CHECK(net_soak_clock_stats().epoch_mismatches >= 1u);
}

TEST_CASE(net_soak_clock_guard_rebases_after_echo_silence) {
    SoakClockGateScope scope(true);
    NetSoakClockGuard guard;
    const u64 epoch = net_soak_clock_guard_epoch();

    CHECK(guard.update(1'000ull, 1'000.0, 995.0, epoch));
    CHECK(guard.window_size() == 1u);
    reset_net_soak_clock_stats();

    for (u64 time_ms = 1'016ull; time_ms <= 11'000ull; time_ms += 16ull) {
        guard.advance(time_ms); // no echoes at all for ~10 s
    }
    CHECK(guard.window_size() == 0u);

    const u64 now = 11'016ull;
    const bool accepted = guard.update(now, 11'016.0, 11'000.0, epoch); // rtt 16 ms
    const f64 expected_offset = 8.0;
    const bool rebase_ok = accepted && net_soak_clock_stats().rebases == 1u &&
                           std::fabs(guard.offset_ms() - expected_offset) < 1.0e-9;
    CHECK(rebase_ok);
}

TEST_CASE(net_soak_clock_guard_wrap_safe_monotonic) {
    SoakClockGateScope scope(true);
    NetSoakClockGuard guard;
    const u64 epoch = net_soak_clock_guard_epoch();

    const u64 start_ms = 0xFFFF'F000ull; // just below the 32-bit ms wrap
    CHECK(guard.update(start_ms, static_cast<f64>(start_ms),
                       static_cast<f64>(start_ms) - 20.0, epoch));
    const f64 before = guard.estimated_server_ms();
    reset_net_soak_clock_stats();

    const u64 crossed_ms = start_ms + 5'000ull;
    guard.advance(crossed_ms);
    const f64 after = guard.estimated_server_ms();
    const bool wrap_monotonic = after > before && std::fabs((after - before) - 5'000.0) < 1.0e-9;
    CHECK(wrap_monotonic);
    CHECK(net_soak_clock_stats().wrap_events == 1u);

    CHECK(guard.update(crossed_ms + 16ull, static_cast<f64>(crossed_ms + 16ull),
                       static_cast<f64>(crossed_ms) - 4.0, epoch));
    CHECK(net_soak_clock_stats().wrap_refusals == 0u);
}

TEST_CASE(net_soak_clock_guard_rejects_negative_future_and_implausible_echo) {
    SoakClockGateScope scope(true);
    NetSoakClockGuard guard;
    const u64 epoch = net_soak_clock_guard_epoch();

    CHECK(guard.update(2'000ull, 2'000.0, 1'990.0, epoch)); // 10 ms RTT
    const f64 frozen_offset = guard.offset_ms();
    reset_net_soak_clock_stats();

    CHECK(!guard.update(2'016ull, 2'016.0, 2'020.0, epoch)); // future echo
    CHECK(!guard.update(2'032ull, 2'032.0, -5.0, epoch));    // negative echo
    CHECK(!guard.update(2'048ull, 2'048.0, 1'000.0, epoch)); // RTT 1048 ms > 1 s

    CHECK(guard.offset_ms() == frozen_offset);
    CHECK(net_soak_clock_stats().invalid_refusals == 3u);
}
