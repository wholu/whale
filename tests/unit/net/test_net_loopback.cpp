#include "whale/net/NetClient.h"
#include "whale/net/NetLoopback.h"
#include "whale/net/NetReplication.h"
#include "whale/net/NetServer.h"

#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace {

using namespace whale;
using namespace whale::net;

constexpr u16 kPort = 7300;
constexpr u32 kSessionHash = 0xCAFEBABEu;
constexpr u32 kSchema = 0x10203040u;
constexpr u32 kEntityCount = 12;

struct ScenarioResult {
    bool converged = false;
    u64 transcript = 0;
    u32 applied_min = 0;
};

void hash_bytes(u64& hash, const void* data, usize size) {
    const auto* bytes = static_cast<const u8*>(data);
    for (usize index = 0; index < size; ++index) {
        hash ^= bytes[index];
        hash *= 1099511628211ull;
    }
}

void hash_u32(u64& hash, u32 value) {
    u8 bytes[4] = {static_cast<u8>(value), static_cast<u8>(value >> 8),
                   static_cast<u8>(value >> 16), static_cast<u8>(value >> 24)};
    hash_bytes(hash, bytes, sizeof(bytes));
}

void hash_client_state(u64& hash, const ReplicationClient& client, u32 tick) {
    hash_u32(hash, tick);
    const std::vector<ReplicatedEntity> entities = client.entities();
    hash_u32(hash, static_cast<u32>(entities.size()));
    for (const ReplicatedEntity& entity : entities) {
        hash_u32(hash, pack_net_id(entity.id));
        hash_u32(hash, static_cast<u32>(std::lround(entity.state.position.x * 1024.0f)));
        hash_u32(hash, static_cast<u32>(std::lround(entity.state.position.y * 1024.0f)));
        hash_u32(hash, static_cast<u32>(std::lround(entity.state.position.z * 1024.0f)));
        hash_u32(hash, entity.state.user_state);
    }
}

ScenarioResult run_scenario(u32 seed) {
    ScenarioResult result;
    result.transcript = 1469598103934665603ull;
    hash_u32(result.transcript, seed);

    LoopbackConfig link;
    link.latency_ms = 80;
    link.jitter_ms = 20;
    link.loss_percent = 2;
    link.seed = seed;

    LoopbackNetwork network(seed);
    auto server_transport = network.create_transport(link);
    auto server = std::make_unique<NetServer>(std::move(server_transport), NetServerConfig{
        .port = kPort,
        .session_hash = kSessionHash,
        .max_clients = 4,
        .handshake_timeout_us = kHandshakeTimeoutUs,
        .nonce_seed = seed,
    });
    if (!server->start()) {
        return result;
    }

    std::vector<std::unique_ptr<NetClient>> clients;
    std::vector<ReplicationClient> replication_clients;
    for (u32 index = 0; index < 2; ++index) {
        auto transport = network.create_transport(link);
        NetClientConfig config;
        config.session_hash = kSessionHash;
        config.build_id = 100u + index;
        config.content_hash = 200u + index;
        config.nonce_seed = seed + index;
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
        // The server only becomes Active after it processes Ready, which can be
        // one poll later than the client's optimistic transition.
        return server->active_peers().size() == clients.size();
    };

    u64 now = 0;
    for (; now <= 1'000'000ull && !all_active(); now += 1000ull) {
        server->poll(now);
        for (auto& client : clients) {
            client->poll(now);
        }
    }
    if (!all_active()) {
        return result;
    }

    std::vector<NetConnectionId> server_connections;
    server_connections.reserve(clients.size());
    for (const auto& client : clients) {
        for (const NetServerPeer& peer : server->peers()) {
            if (peer.state == HandshakeState::Active && peer.player_id == client->player_id()) {
                server_connections.push_back(peer.connection);
                break;
            }
        }
    }
    if (server_connections.size() != clients.size()) {
        return result;
    }

    ReplicationServer replication(kSchema);
    for (const NetConnectionId connection : server_connections) {
        replication.add_client(connection);
        replication_clients.emplace_back(kSchema);
    }

    std::vector<NetId> entities;
    entities.reserve(kEntityCount);
    for (u32 index = 0; index < kEntityCount; ++index) {
        NetEntityState state;
        state.position = Vec3(static_cast<f32>(index) * 1.5f, 0.5f,
                              static_cast<f32>(index % 3u) * 2.0f);
        state.rotation = Quat::from_euler(0.0f, static_cast<f32>(index) * 0.1f, 0.0f);
        state.archetype = 1u;
        state.owner = 1u;
        state.user_state = index;
        entities.push_back(replication.spawn(state));
    }

    const u64 start_now = now;
    const u64 end_now = start_now + 2'000'000ull;
    u64 next_snapshot_us = start_now;
    u32 tick = 0;
    std::vector<u32> applied(clients.size(), 0);

    for (u64 snap_now = start_now; snap_now <= end_now; snap_now += 1000ull) {
        server->poll(snap_now);
        for (auto& client : clients) {
            client->poll(snap_now);
        }

        ServerMessage server_message;
        while (server->receive(server_message)) {
            u32 ack_tick = 0;
            if (decode_snapshot_ack(server_message.message.payload, ack_tick)) {
                replication.acknowledge(server_message.connection, ack_tick);
            }
        }

        for (usize index = 0; index < clients.size(); ++index) {
            NetMessage message;
            while (clients[index]->receive(message)) {
                if (message.payload.empty() ||
                    message.payload[0] != static_cast<u8>(NetMessageType::Snapshot)) {
                    continue;
                }
                u32 applied_tick = 0;
                if (replication_clients[index].receive_snapshot(message.payload, applied_tick)) {
                    ++applied[index];
                    hash_client_state(result.transcript, replication_clients[index], applied_tick);
                    const std::vector<u8> ack = encode_snapshot_ack(applied_tick);
                    (void)clients[index]->send_unreliable(ack, snap_now);
                }
            }
        }

        if (snap_now >= next_snapshot_us) {
            const f32 elapsed =
                static_cast<f32>(snap_now - start_now) / 1'000'000.0f;
            if (elapsed <= 1.0f) {
                for (u32 index = 0; index < kEntityCount; ++index) {
                    NetEntityState state;
                    state.position = Vec3(static_cast<f32>(index) * 1.5f + elapsed * 3.0f, 0.5f,
                                          static_cast<f32>(index % 3u) * 2.0f);
                    state.rotation = Quat::from_euler(0.0f, static_cast<f32>(index) * 0.1f, 0.0f);
                    state.archetype = 1u;
                    state.owner = 1u;
                    state.user_state = index;
                    (void)replication.update(entities[index], state);
                }
            }

            for (const NetConnectionId connection : server_connections) {
                const auto chunks = replication.build_snapshot(connection, tick);
                for (const std::vector<u8>& chunk : chunks) {
                    (void)server->send_unreliable(connection, chunk, snap_now);
                }
            }
            ++tick;
            next_snapshot_us += 33'333ull;
        }
    }

    result.applied_min = applied.empty() ? 0u : applied[0];
    for (const u32 count : applied) {
        result.applied_min = std::min(result.applied_min, count);
    }

    result.converged = true;
    for (usize index = 0; index < clients.size(); ++index) {
        if (replication_clients[index].entity_count() != kEntityCount) {
            result.converged = false;
        }
        for (const NetId id : entities) {
            const NetEntityState* server_state = replication.find(id);
            const NetEntityState* client_state = replication_clients[index].find(id);
            if (server_state == nullptr || client_state == nullptr) {
                result.converged = false;
                continue;
            }
            const f32 error = std::fabs(server_state->position.x - client_state->position.x) +
                              std::fabs(server_state->position.y - client_state->position.y) +
                              std::fabs(server_state->position.z - client_state->position.z);
            if (error > 0.01f) {
                result.converged = false;
            }
        }
        hash_u32(result.transcript, replication_clients[index].last_applied_tick());
        hash_u32(result.transcript, static_cast<u32>(replication_clients[index].snapshots_applied()));
    }

    return result;
}

// RAII gate/counter guard: every rearm test restores the process-wide default
// (OFF) and zeroed diagnostics on exit, even when a REQUIRE aborts the case.
struct RearmGuard {
    explicit RearmGuard(bool enabled) noexcept {
        set_loopback_rearm_enabled(enabled);
        reset_loopback_rearm_stats();
    }
    ~RearmGuard() {
        set_loopback_rearm_enabled(false);
        reset_loopback_rearm_stats();
    }
    RearmGuard(const RearmGuard&) = delete;
    RearmGuard& operator=(const RearmGuard&) = delete;
};

usize drain_events(LoopbackTransport& transport, TransportEventType type) {
    usize count = 0;
    TransportEvent event;
    while (transport.receive(event)) {
        if (event.type == type) {
            ++count;
        }
    }
    return count;
}

} // namespace

TEST_CASE(net_loopback_two_clients_converge_at_30hz_with_loss) {
    const ScenarioResult result = run_scenario(4242u);
    CHECK(result.converged);
    CHECK(result.applied_min >= 30u);
}

TEST_CASE(net_loopback_destroyed_endpoint_breaks_reciprocal_links) {
    LoopbackNetwork network;
    auto listener = network.create_transport(LoopbackConfig{});
    REQUIRE(listener->listen(7400u));

    // The sender has latency so its packet is still scheduled when the
    // destination is destroyed.
    LoopbackConfig slow;
    slow.latency_ms = 50;
    auto sender = network.create_transport(slow);
    const NetConnectionId sender_connection =
        sender->connect(TransportAddress::loopback(7400u));
    REQUIRE(sender_connection != kInvalidConnection);

    TransportEvent sender_connected;
    REQUIRE(sender->receive(sender_connected));
    CHECK(sender_connected.type == TransportEventType::Connected);

    TransportEvent listener_connected;
    REQUIRE(listener->receive(listener_connected));
    REQUIRE(listener_connected.type == TransportEventType::Connected);

    const u8 payload[] = {1u, 2u, 3u};
    REQUIRE(sender->send(sender_connection, ChannelId::Unreliable, payload));

    // Destroy the destination: the sender's reciprocal link and the scheduled
    // packet both pointed at it. A later send/disconnect/poll must be harmless,
    // and the sender must LEARN that the peer is gone: the destructor publishes
    // a Disconnected event (the ghost-peer fix). Without that event a server
    // would keep the destroyed client's slot forever.
    listener.reset();
    CHECK(!sender->send(sender_connection, ChannelId::Unreliable, payload));
    sender->disconnect(sender_connection);
    sender->poll(1'000'000u);

    TransportEvent event;
    usize disconnected_events = 0;
    while (sender->receive(event)) {
        CHECK(event.type == TransportEventType::Disconnected);
        CHECK(event.connection == sender_connection);
        ++disconnected_events;
    }
    // Exactly one event: the peer-side announcement. The sender's own
    // disconnect is a no-op because the reciprocal link is already gone.
    CHECK(disconnected_events == 1u);
}

TEST_CASE(net_loopback_deterministic_replay) {
    const ScenarioResult first = run_scenario(777u);
    const ScenarioResult second = run_scenario(777u);
    CHECK(first.converged);
    CHECK(second.converged);
    CHECK(first.transcript == second.transcript);
    CHECK(first.applied_min == second.applied_min);
}

// (1) Gate-off baseline: the original listen/connect/send/poll path is unchanged.
TEST_CASE(net_loopback_rearm_off_baseline_parity) {
    RearmGuard guard(false);
    LoopbackNetwork network;
    auto listener = network.create_transport();
    REQUIRE(listener->listen(7500u));

    // With the gate off, connect() deliberately does not require a local
    // listen(), as before the port.
    auto peer = network.create_transport();
    const NetConnectionId connection = peer->connect(TransportAddress::loopback(7500u));
    REQUIRE(connection != kInvalidConnection);

    TransportEvent event;
    REQUIRE(listener->receive(event));
    CHECK(event.type == TransportEventType::Connected);
    REQUIRE(peer->receive(event));
    CHECK(event.type == TransportEventType::Connected);

    const u8 payload[] = {10u, 11u, 12u};
    REQUIRE(peer->send(connection, ChannelId::Unreliable, payload));
    listener->poll(1'000u);
    REQUIRE(listener->receive(event));
    CHECK(event.type == TransportEventType::Message);
    CHECK(event.data == std::vector<u8>(payload, payload + sizeof(payload)));
    CHECK(listener->stats().packets_received == 1u);

    CHECK(loopback_stale_events_dropped() == 0u);
    CHECK(loopback_stale_packets_dropped() == 0u);
    CHECK(loopback_stale_links_purged() == 0u);
    CHECK(loopback_aborted_connections() == 0u);
    CHECK(loopback_gen_mismatches() == 0u);
    CHECK(loopback_relisten_count() == 0u);
}

// (2) Host-chain integration: stop() -> start() reaches a repeated listen() and
// starts a fresh session without a literal StopListening() API.
TEST_CASE(net_loopback_rearm_stop_start_fresh_session) {
    RearmGuard guard(true);
    LoopbackNetwork network;
    auto server_transport = network.create_transport();
    LoopbackTransport* raw_server = server_transport.get();
    auto server = std::make_unique<NetServer>(std::move(server_transport), NetServerConfig{
        .port = 7510u,
        .session_hash = kSessionHash,
        .max_clients = 2u,
        .handshake_timeout_us = kHandshakeTimeoutUs,
        .nonce_seed = 7u,
    });
    REQUIRE(server->start());

    LoopbackConfig slow;
    slow.latency_ms = 50u;
    auto client = network.create_transport(slow);
    REQUIRE(client->listen(7511u));
    const NetConnectionId connection = client->connect(TransportAddress::loopback(7510u));
    REQUIRE(connection != kInvalidConnection);

    // Delayed packet is still in the shared schedule; the server-side Connected
    // event is deliberately left queued.
    const u8 payload[] = {1u, 2u, 3u};
    REQUIRE(client->send(connection, ChannelId::Unreliable, payload));

    server->stop(0u);
    REQUIRE(server->start());

    CHECK(loopback_relisten_count() == 1u);
    CHECK(loopback_stale_events_dropped() >= 1u);
    CHECK(loopback_stale_packets_dropped() >= 1u);
    // One local link plus its reciprocal on the client.
    CHECK(loopback_stale_links_purged() == 2u);

    server->poll(1'000'000ull);
    CHECK(raw_server->stats().packets_received == 0u);
    CHECK(!client->send(connection, ChannelId::Unreliable, payload));
}

// (3) A connect() from an endpoint with no live listener is aborted before any
// reciprocal state is created.
TEST_CASE(net_loopback_rearm_connect_without_listener_aborted) {
    RearmGuard guard(true);
    LoopbackNetwork network;
    auto listener = network.create_transport();
    REQUIRE(listener->listen(7520u));
    auto caller = network.create_transport(); // never listens

    CHECK(caller->connect(TransportAddress::loopback(7520u)) == kInvalidConnection);
    CHECK(loopback_aborted_connections() == 1u);

    caller->poll(1'000u);
    listener->poll(1'000u);
    TransportEvent event;
    CHECK(!caller->receive(event));
    CHECK(!listener->receive(event));
    CHECK(loopback_stale_links_purged() == 0u);
    CHECK(loopback_relisten_count() == 0u);
}

// (4) An in-flight packet from a retired session is refused on delivery, while
// a packet scheduled after the rearm still reaches the same peer.
TEST_CASE(net_loopback_rearm_stale_generation_packet_rejected) {
    RearmGuard guard(true);
    LoopbackNetwork network;
    auto receiver = network.create_transport();
    REQUIRE(receiver->listen(7530u));

    LoopbackConfig slow;
    slow.latency_ms = 50u;
    auto sender = network.create_transport(slow);
    REQUIRE(sender->listen(7531u));
    const NetConnectionId first = sender->connect(TransportAddress::loopback(7530u));
    REQUIRE(first != kInvalidConnection);
    CHECK(drain_events(*sender, TransportEventType::Connected) == 1u);
    CHECK(drain_events(*receiver, TransportEventType::Connected) == 1u);

    const u8 stale[] = {9u};
    REQUIRE(sender->send(first, ChannelId::Unreliable, stale));

    // A different listener restarts and bumps the session generation. That
    // packet is not in the rearmed endpoint's own schedule, so it survives the
    // purge and is refused on delivery instead.
    auto rearm_source = network.create_transport();
    REQUIRE(rearm_source->listen(7532u));
    REQUIRE(rearm_source->listen(7532u));
    CHECK(loopback_relisten_count() == 1u);
    CHECK(loopback_stale_links_purged() == 0u);

    receiver->poll(1'000'000ull);
    CHECK(receiver->stats().packets_received == 0u);
    CHECK(loopback_gen_mismatches() >= 1u);
    CHECK(loopback_stale_packets_dropped() >= 1u);

    // A rearm retires the old link; a fresh connection in the new generation
    // is required before the sender can deliver again.
    const NetConnectionId second = sender->connect(TransportAddress::loopback(7530u));
    REQUIRE(second != kInvalidConnection);
    const u8 fresh[] = {42u};
    REQUIRE(sender->send(second, ChannelId::Unreliable, fresh));
    receiver->poll(2'000'000ull);
    CHECK(receiver->stats().packets_received == 1u);

    bool saw_fresh = false;
    TransportEvent event;
    while (receiver->receive(event)) {
        if (event.type == TransportEventType::Message && !event.data.empty() &&
            event.data[0] == 42u) {
            saw_fresh = true;
        }
    }
    CHECK(saw_fresh);
}

// (5) Rebinding to a new port retires the old address; a same-port re-listen is
// an idempotent rearm with exactly one Disconnected per peer each time.
TEST_CASE(net_loopback_rearm_relisten_port_change_and_idempotence) {
    RearmGuard guard(true);
    LoopbackNetwork network;
    auto listener = network.create_transport();
    REQUIRE(listener->listen(7540u));
    auto peer = network.create_transport();
    REQUIRE(peer->listen(7541u));
    const NetConnectionId old = peer->connect(TransportAddress::loopback(7540u));
    REQUIRE(old != kInvalidConnection);
    CHECK(drain_events(*peer, TransportEventType::Connected) == 1u);

    REQUIRE(listener->listen(7542u));
    CHECK(listener->local_address().port == 7542u);
    CHECK(loopback_relisten_count() == 1u);
    CHECK(drain_events(*peer, TransportEventType::Disconnected) == 1u);

    auto stranger = network.create_transport();
    REQUIRE(stranger->listen(7543u));
    CHECK(stranger->connect(TransportAddress::loopback(7540u)) == kInvalidConnection);

    const NetConnectionId fresh = peer->connect(TransportAddress::loopback(7542u));
    REQUIRE(fresh != kInvalidConnection);
    CHECK(drain_events(*peer, TransportEventType::Connected) == 1u);

    REQUIRE(listener->listen(7542u)); // same port: still a fresh session
    CHECK(loopback_relisten_count() == 2u);
    CHECK(drain_events(*peer, TransportEventType::Disconnected) == 1u);
    CHECK(loopback_stale_links_purged() == 4u);
}
