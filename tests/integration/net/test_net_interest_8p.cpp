#include "whale/net/NetClient.h"
#include "whale/net/NetDormancy.h"
#include "whale/net/NetLoopback.h"
#include "whale/net/NetReplication.h"
#include "whale/net/NetServer.h"

#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <vector>

namespace {

using namespace whale;
using namespace whale::net;

constexpr u16 kPort = 7410u;
constexpr u32 kSessionHash = 0x51A7E5u;
constexpr u32 kSchema = 0x778899AAu;
constexpr u32 kClients = 8u;
constexpr u32 kPlayers = 8u;
constexpr u32 kDormantProps = 24u;
constexpr u32 kHiddenProps = 24u;
constexpr u32 kWorldProps = 120u;
constexpr u32 kFarProps = 24u;

NetEntityState make_state(f32 x, f32 y, f32 z, u32 owner, u32 user_state) {
    NetEntityState state;
    state.position = Vec3(x, y, z);
    state.rotation = Quat::identity();
    state.archetype = 1u;
    state.owner = owner;
    state.user_state = user_state;
    return state;
}

struct Session {
    std::unique_ptr<LoopbackNetwork> network;
    std::unique_ptr<NetServer> server;
    std::vector<std::unique_ptr<NetClient>> clients;
    std::vector<NetConnectionId> connections;
    ReplicationServer replication{kSchema};
    std::vector<ReplicationClient> decoders;
    std::vector<NetId> owned;
    std::vector<NetId> dormant_ids;
    std::vector<NetId> hidden_ids;
    std::vector<NetId> world_ids;
    std::vector<NetId> far_ids;
    NetId dormant_probe{};
    NetId hidden_probe{};
    NetId far_probe{};
    u64 now = 0;
    u32 tick = 0;
    std::vector<u64> bytes_at_second_start;
};

bool handshake(Session& session) {
    session.network = std::make_unique<LoopbackNetwork>(2024u);
    LoopbackConfig link;
    link.latency_ms = 40;
    link.jitter_ms = 5;
    link.loss_percent = 0;
    link.seed = 2024u;

    session.server = std::make_unique<NetServer>(
        session.network->create_transport(link),
        NetServerConfig{.port = kPort,
                        .session_hash = kSessionHash,
                        .max_clients = kClients,
                        .handshake_timeout_us = kHandshakeTimeoutUs,
                        .nonce_seed = 2024u});
    if (!session.server->start()) {
        return false;
    }

    for (u32 index = 0; index < kClients; ++index) {
        NetClientConfig config;
        config.session_hash = kSessionHash;
        config.build_id = 900u + index;
        config.content_hash = 1000u + index;
        config.nonce_seed = 2024u + index;
        auto client = std::make_unique<NetClient>(session.network->create_transport(link), config);
        if (!client->connect(TransportAddress::loopback(kPort), 0)) {
            return false;
        }
        session.clients.push_back(std::move(client));
    }

    u64 now = 0;
    for (; now <= 2'000'000ull; now += 1000ull) {
        session.server->poll(now);
        for (auto& client : session.clients) {
            client->poll(now);
        }
        bool all_active = session.server->active_peers().size() == kClients;
        for (const auto& client : session.clients) {
            all_active = all_active && client->state() == HandshakeState::Active;
        }
        if (all_active) {
            break;
        }
    }
    session.now = now;

    const std::vector<NetServerPeer> peers = session.server->peers();
    session.connections.assign(kClients, kInvalidConnection);
    for (u32 index = 0; index < kClients; ++index) {
        for (const NetServerPeer& peer : peers) {
            if (peer.state == HandshakeState::Active &&
                peer.player_id == session.clients[index]->player_id()) {
                session.connections[index] = peer.connection;
                break;
            }
        }
        if (session.connections[index] == kInvalidConnection) {
            return false;
        }
    }
    return true;
}

bool build_world(Session& session) {
    session.replication.configure_interest(InterestSettings{
        .cell_size = 32.0f,
        .world_half_extent = 1024.0f,
        .radius = 80.0f,
        .leave_radius = 88.0f,
        .view_cone_cos = -1.0f,
        .view_cone_near_radius = 2.0f,
    });
    BandwidthSettings bandwidth;
    bandwidth.bytes_per_second = 24u * 1024u;
    bandwidth.snapshot_hz = 30u;
    bandwidth.max_snapshot_payload = 1100u;
    session.replication.set_bandwidth_budget(bandwidth);

    for (u32 index = 0; index < kPlayers; ++index) {
        const f32 angle = static_cast<f32>(index) * 6.2831853f / static_cast<f32>(kPlayers);
        const u32 player = session.clients[index]->player_id();
        const NetId id = session.replication.spawn(
            make_state(std::cos(angle) * 30.0f, 0.5f, std::sin(angle) * 30.0f, player, index));
        session.owned.push_back(id);
        session.replication.set_client_player(session.connections[index], player);
        session.replication.set_client_viewpoint(
            session.connections[index],
            Vec3(std::cos(angle) * 30.0f, 0.5f, std::sin(angle) * 30.0f),
            Vec3(-std::sin(angle), 0.0f, std::cos(angle)));
        session.decoders.emplace_back(kSchema);
    }

    for (u32 index = 0; index < kDormantProps; ++index) {
        const NetId id = session.replication.spawn(
            make_state(-8.0f + static_cast<f32>(index) * 0.6f, 0.5f,
                       -4.0f + static_cast<f32>(index % 6u) * 1.5f, 0u, 100u + index));
        session.dormant_ids.push_back(id);
    }
    for (u32 index = 0; index < kHiddenProps; ++index) {
        const NetId id = session.replication.spawn(
            make_state(6.0f + static_cast<f32>(index) * 0.5f, 0.5f,
                       -2.0f + static_cast<f32>(index % 5u) * 1.5f, 0u, 200u + index));
        session.replication.set_hidden(id, true);
        session.hidden_ids.push_back(id);
    }
    for (u32 index = 0; index < kWorldProps; ++index) {
        const f32 x = -220.0f + static_cast<f32>(index % 15u) * 31.0f;
        const f32 z = -220.0f + static_cast<f32>(index / 15u) * 62.0f;
        const NetId id = session.replication.spawn(make_state(x, 0.5f, z, 0u, 300u + index));
        session.world_ids.push_back(id);
    }
    for (u32 index = 0; index < kFarProps; ++index) {
        const NetId id = session.replication.spawn(
            make_state(900.0f + static_cast<f32>(index), 0.5f, 900.0f, 0u, 500u + index));
        session.far_ids.push_back(id);
    }

    session.dormant_probe = session.dormant_ids.front();
    session.hidden_probe = session.hidden_ids.front();
    session.far_probe = session.far_ids.front();
    session.bytes_at_second_start.assign(kClients, 0u);
    session.replication.begin_tick(0u);
    return true;
}

} // namespace

TEST_CASE(net_interest_eight_players_respect_bandwidth_cap) {
    Session session;
    REQUIRE(handshake(session));
    REQUIRE(build_world(session));

    const u64 start_now = session.now;
    const u64 end_now = start_now + 10'000'000ull;
    u64 next_snapshot = start_now;
    u32 wake_tick = 0xFFFFFFFFu;
    std::vector<u32> wake_configured(kClients, 0xFFFFFFFFu);
    std::vector<u32> wake_full_sent(kClients, 0xFFFFFFFFu);

    std::vector<u64> second_bytes(kClients, 0u);
    u32 second = 0;
    u32 observed_seconds = 0;

    for (u64 now = start_now; now <= end_now; now += 1000ull) {
        session.server->poll(now);
        for (auto& client : session.clients) {
            client->poll(now);
        }

        ServerMessage incoming;
        while (session.server->receive(incoming)) {
            u32 ack_tick = 0;
            if (decode_snapshot_ack(incoming.message.payload, ack_tick)) {
                session.replication.acknowledge(incoming.connection, ack_tick);
            }
        }

        for (u32 index = 0; index < kClients; ++index) {
            NetMessage message;
            while (session.clients[index]->receive(message)) {
                if (message.payload.empty()) {
                    continue;
                }
                const u8 type = message.payload[0];
                if (type == static_cast<u8>(NetMessageType::Snapshot)) {
                    u32 applied_tick = 0;
                    if (session.decoders[index].receive_snapshot(message.payload, applied_tick)) {
                        const std::vector<u8> ack = encode_snapshot_ack(applied_tick);
                        (void)session.clients[index]->send_unreliable(ack, now);
                    }
                } else if (type == static_cast<u8>(NetMessageType::Wake)) {
                    std::vector<NetId> woken;
                    if (decode_wake_batch(message.payload, woken)) {
                        for (const NetId id : woken) {
                            session.replication.acknowledge_wake(session.connections[index], id);
                        }
                    }
                }
            }
        }

        if (now >= next_snapshot) {
            const u32 tick = session.tick;
            session.replication.begin_tick(tick);

            // After all clients have acked the initial spawn, sleep the props.
            if (tick == 40u) {
                for (const NetId id : session.dormant_ids) {
                    session.replication.set_dormant(id, true, tick);
                }
            }
            if (tick == 41u) {
                for (const NetId id : session.dormant_ids) {
                    REQUIRE(session.replication.dormancy_state(id) == DormancyState::Dormant);
                }
                // Move one dormant prop on the authority. It must not reach any
                // client until it is woken.
                REQUIRE(session.replication.update(session.dormant_probe,
                                                   make_state(40.0f, 0.5f, 40.0f, 0u, 999u)));
            }
            if (tick == 60u) {
                // The frozen clients still hold the pre-dormancy pose.
                for (u32 index = 0; index < kClients; ++index) {
                    const NetEntityState* state =
                        session.decoders[index].find(session.dormant_probe);
                    CHECK(state != nullptr);
                    if (state != nullptr) {
                        CHECK(std::fabs(state->position.x - 40.0f) > 1.0f);
                    }
                }
            }
            if (tick == 120u) {
                session.replication.set_dormant(session.dormant_probe, false, tick);
                wake_tick = tick;
            }
            if (tick == 130u) {
                for (u32 index = 0; index < kClients; ++index) {
                    const NetEntityState* state =
                        session.decoders[index].find(session.dormant_probe);
                    CHECK(state != nullptr);
                    if (state != nullptr) {
                        CHECK_NEAR(state->position.x, 40.0f, 0.05f);
                    }
                    CHECK(wake_configured[index] != 0xFFFFFFFFu);
                    CHECK(wake_full_sent[index] != 0xFFFFFFFFu);
                    CHECK(wake_full_sent[index] <= wake_tick + 3u);
                }
            }

            const f32 elapsed = static_cast<f32>(tick) / 30.0f;
            for (u32 index = 0; index < session.world_ids.size(); ++index) {
                const NetId id = session.world_ids[index];
                const NetEntityState* state = session.replication.find(id);
                if (state == nullptr) {
                    continue;
                }
                NetEntityState moved = *state;
                moved.position.x += std::sin(elapsed + static_cast<f32>(index)) * 0.05f;
                moved.position.z += std::cos(elapsed * 0.5f + static_cast<f32>(index)) * 0.05f;
                (void)session.replication.update(id, moved);
            }

            for (u32 index = 0; index < kClients; ++index) {
                const NetConnectionId connection = session.connections[index];
                const bool full_pending =
                    session.replication.dormancy().has_full_delta(connection, session.dormant_probe);
                const auto chunks = session.replication.build_snapshot(connection, tick);
                if (full_pending && wake_full_sent[index] == 0xFFFFFFFFu &&
                    session.replication.last_sent_record_count(connection) > 0u) {
                    wake_full_sent[index] = tick;
                }
                for (const std::vector<u8>& chunk : chunks) {
                    (void)session.server->send_unreliable(connection, chunk, now);
                }
                for (const std::vector<u8>& wake :
                     session.replication.build_wake_messages(connection, tick)) {
                    (void)session.server->send_reliable(connection, wake, now);
                }
                if (tick >= wake_tick && wake_tick != 0xFFFFFFFFu &&
                    wake_configured[index] == 0xFFFFFFFFu &&
                    session.replication.client_knows(connection, session.dormant_probe)) {
                    const NetEntityState* client_state =
                        session.decoders[index].find(session.dormant_probe);
                    if (client_state != nullptr &&
                        std::fabs(client_state->position.x - 40.0f) < 0.05f) {
                        wake_configured[index] = tick;
                    }
                }
            }

            // Every client's own character must stay relevant.
            if (tick >= 5u) {
                for (u32 index = 0; index < kClients; ++index) {
                    CHECK(session.decoders[index].find(session.owned[index]) != nullptr);
                    CHECK(session.decoders[index].find(session.hidden_probe) == nullptr);
                }
                CHECK(!session.replication.client_knows(session.connections[0], session.far_probe));
            }

            ++session.tick;
            next_snapshot += 33'333ull;

            if (session.tick % 30u == 0u) {
                for (u32 index = 0; index < kClients; ++index) {
                    const u64 total =
                        session.replication.bytes_sent_total(session.connections[index]);
                    second_bytes[index] = total - session.bytes_at_second_start[index];
                    session.bytes_at_second_start[index] = total;
                    CHECK(second_bytes[index] <= 24u * 1024u);
                    ++observed_seconds;
                }
                ++second;
            }
        }
    }

    CHECK(observed_seconds >= kClients * 9u);
    CHECK(wake_tick != 0xFFFFFFFFu);
    CHECK(second >= 9u);
}
