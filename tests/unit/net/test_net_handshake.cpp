#include "whale/core/Log.h"
#include "whale/net/NetClient.h"
#include "whale/net/NetHandshake.h"
#include "whale/net/NetLoopback.h"
#include "whale/net/NetPacket.h"
#include "whale/net/NetServer.h"

#include "test_framework.h"

#include <memory>
#include <span>
#include <string>
#include <vector>

namespace {

using namespace whale;
using namespace whale::net;

constexpr u16 kServerPort = 7100;
constexpr u32 kSessionHash = 0xABCD1234u;

LoopbackConfig clean_link() {
    LoopbackConfig config;
    config.seed = 17;
    return config;
}

void pump(NetServer& server, NetClient& client, u64 now_us) {
    server.poll(now_us);
    client.poll(now_us);
}

// One test owns the process-wide opt-in flag, the diagnostic counters, the
// warning latch and the recent-log ring; the destructor restores all of them so
// unrelated handshake tests keep seeing the legacy path.
class WireGuardScope {
public:
    explicit WireGuardScope(bool enabled)
        : previous_level_(log_level()), previous_guard_(handshake_wire_guard_enabled()) {
        set_handshake_wire_guard_enabled(enabled);
        reset_handshake_wire_guard();
        log_set_level(LogLevel::Trace);
        log_reset_recent_lines();
    }
    ~WireGuardScope() {
        log_set_level(previous_level_);
        log_reset_recent_lines();
        set_handshake_wire_guard_enabled(previous_guard_);
        reset_handshake_wire_guard();
    }
    WireGuardScope(const WireGuardScope&) = delete;
    WireGuardScope& operator=(const WireGuardScope&) = delete;

private:
    LogLevel previous_level_;
    bool previous_guard_;
};

unsigned wire_warning_lines() {
    unsigned result = 0;
    for (const std::string& line : log_recent_lines()) {
        if (line.find("[net.handshake.wire]") != std::string::npos &&
            line.find("wire type refused") != std::string::npos) {
            ++result;
        }
    }
    return result;
}

unsigned size_warning_lines() {
    unsigned result = 0;
    for (const std::string& line : log_recent_lines()) {
        if (line.find("[net.handshake.size]") != std::string::npos &&
            line.find("size envelope refused") != std::string::npos) {
            ++result;
        }
    }
    return result;
}

// Same RAII discipline for the separate size-envelope guard: it owns the size
// switch, its counters/latch, the wire switch (forced off so the two diagnostic
// families stay independent) and the recent-log ring used for warning counts.
class SizeGuardScope {
public:
    explicit SizeGuardScope(bool enabled)
        : previous_level_(log_level()),
          previous_size_(handshake_size_guard_enabled()),
          previous_wire_(handshake_wire_guard_enabled()) {
        set_handshake_wire_guard_enabled(false);
        reset_handshake_wire_guard();
        set_handshake_size_guard_enabled(enabled);
        reset_handshake_size_guard();
        log_set_level(LogLevel::Trace);
        log_reset_recent_lines();
    }
    ~SizeGuardScope() {
        log_set_level(previous_level_);
        log_reset_recent_lines();
        set_handshake_size_guard_enabled(previous_size_);
        reset_handshake_size_guard();
        set_handshake_wire_guard_enabled(previous_wire_);
        reset_handshake_wire_guard();
    }
    SizeGuardScope(const SizeGuardScope&) = delete;
    SizeGuardScope& operator=(const SizeGuardScope&) = delete;

private:
    LogLevel previous_level_;
    bool previous_size_;
    bool previous_wire_;
};

std::vector<u8> reliable_datagram(u32 reliable_seq, std::span<const u8> payload) {
    PacketHeader header;
    header.flags = static_cast<u16>(PacketFlag::Reliable);
    header.sequence = 900u + reliable_seq;
    header.reliable_seq = reliable_seq;
    header.channel = static_cast<u8>(ChannelId::Reliable);
    return encode_packet(header, payload);
}

std::vector<u8> unreliable_datagram(u32 sequence, std::span<const u8> payload) {
    PacketHeader header;
    header.sequence = sequence;
    header.channel = static_cast<u8>(ChannelId::Unreliable);
    return encode_packet(header, payload);
}

// A listening but deliberately silent server transport. The peer's connection
// id is learned from its own Connected event, then all inbound events (the
// client's Hello) are dropped so the client stays in Connecting. That makes a
// raw datagram injected from this endpoint the only message the client sees.
struct SilentServerClient {
    explicit SilentServerClient(u16 port) : network(31u) {
        server = network.create_transport(clean_link());
        if (!server->listen(port)) {
            return;
        }
        auto client_transport = network.create_transport(clean_link());
        NetClientConfig config;
        config.session_hash = kSessionHash;
        config.content_hash = 88u;
        client = std::make_unique<NetClient>(std::move(client_transport), config);
        if (!client->connect(TransportAddress::loopback(port), 0)) {
            return;
        }
        client->poll(0);
        server->poll(0);
        TransportEvent event;
        while (server->receive(event)) {
            if (event.type == TransportEventType::Connected) {
                server_connection = event.connection;
            }
        }
        ready = client->connection_id() != kInvalidConnection &&
                server_connection != kInvalidConnection;
    }

    LoopbackNetwork network;
    std::unique_ptr<LoopbackTransport> server;
    std::unique_ptr<NetClient> client;
    NetConnectionId server_connection = kInvalidConnection;
    bool ready = false;
};

} // namespace

TEST_CASE(net_handshake_accepts_matching_session) {
    LoopbackNetwork network(5u);
    auto server_transport = network.create_transport(clean_link());
    auto client_transport = network.create_transport(clean_link());

    NetServerConfig server_config;
    server_config.port = kServerPort;
    server_config.session_hash = kSessionHash;
    NetServer server(std::move(server_transport), server_config);
    REQUIRE(server.start());

    NetClientConfig client_config;
    client_config.session_hash = kSessionHash;
    client_config.build_id = 77u;
    client_config.content_hash = 88u;
    NetClient client(std::move(client_transport), client_config);
    REQUIRE(client.connect(TransportAddress::loopback(kServerPort), 0));

    for (u64 now = 0; now <= 2'000'000ull &&
                     (client.state() != HandshakeState::Active ||
                      server.active_peers().empty());
         now += 1000ull) {
        pump(server, client, now);
    }

    CHECK(client.state() == HandshakeState::Active);
    CHECK(client.player_id() != 0u);
    const std::vector<NetConnectionId> active = server.active_peers();
    REQUIRE(active.size() == 1u);
    const NetConnectionId server_connection = active[0];
    const NetServerPeer peer = server.peer(server_connection);
    CHECK(peer.state == HandshakeState::Active);
    CHECK(peer.player_id == client.player_id());

    const std::vector<u8> ping = {0x40u, 2u, 3u, 4u};
    REQUIRE(client.send_reliable(ping, 2'100'000ull));
    bool delivered = false;
    for (u64 now = 2'100'000ull; now <= 2'500'000ull && !delivered; now += 1000ull) {
        pump(server, client, now);
        ServerMessage message;
        while (server.receive(message)) {
            if (message.connection == server_connection && message.message.payload == ping) {
                delivered = true;
            }
        }
    }
    if (!delivered) {
        const NetConnection* server_channel = server.connection(server_connection);
        std::printf("    ping missing: client_closed=%d server_channel=%d "
                    "client_pkts=%llu client_bytes=%llu server_pkts=%llu server_bytes=%llu\n",
                    client.connection() != nullptr && client.connection()->closed(),
                    server_channel != nullptr,
                    static_cast<unsigned long long>(client.connection()->stats().packets_sent),
                    static_cast<unsigned long long>(client.connection()->stats().bytes_sent),
                    server_channel != nullptr
                        ? static_cast<unsigned long long>(server_channel->stats().packets_received)
                        : 0ull,
                    server_channel != nullptr
                        ? static_cast<unsigned long long>(server_channel->stats().bytes_received)
                        : 0ull);
    }
    CHECK(delivered);
}

TEST_CASE(net_handshake_rejects_version_mismatch) {
    LoopbackNetwork network(6u);
    auto server_transport = network.create_transport(clean_link());
    auto client_transport = network.create_transport(clean_link());

    NetServerConfig server_config;
    server_config.port = 7101;
    server_config.session_hash = kSessionHash;
    NetServer server(std::move(server_transport), server_config);
    REQUIRE(server.start());

    NetClientConfig client_config;
    client_config.session_hash = kSessionHash ^ 0x1u;
    NetClient client(std::move(client_transport), client_config);
    REQUIRE(client.connect(TransportAddress::loopback(7101), 0));

    for (u64 now = 0; now <= 1'000'000ull && client.state() != HandshakeState::Rejected;
         now += 1000ull) {
        pump(server, client, now);
    }

    CHECK(client.state() == HandshakeState::Rejected);
    CHECK(client.rejection() == HandshakeRejectReason::VersionMismatch);
    CHECK(client.rejection_hash() == kSessionHash);

    const std::vector<NetServerPeer> peers = server.peers();
    REQUIRE(peers.size() == 1u);
    CHECK(peers[0].state == HandshakeState::Rejected);
    CHECK(peers[0].rejection == HandshakeRejectReason::VersionMismatch);
}

TEST_CASE(net_handshake_times_out_without_server) {
    LoopbackNetwork network(8u);
    auto silent_server = network.create_transport(clean_link());
    REQUIRE(silent_server->listen(7102));

    auto client_transport = network.create_transport(clean_link());
    NetClientConfig client_config;
    client_config.session_hash = kSessionHash;
    client_config.handshake_timeout_us = kHandshakeTimeoutUs;
    NetClient client(std::move(client_transport), client_config);
    REQUIRE(client.connect(TransportAddress::loopback(7102), 0));

    for (u64 now = 0; now <= kHandshakeTimeoutUs + 200'000ull; now += 10'000ull) {
        client.poll(now);
    }

    CHECK(client.state() == HandshakeState::TimedOut);
}

// --- Opt-in wire-type guard, at type-byte level) ---

TEST_CASE(net_handshake_wire_guard_supports_real_handshake) {
    WireGuardScope guard(true);
    LoopbackNetwork network(32u);
    auto server_transport = network.create_transport(clean_link());
    auto client_transport = network.create_transport(clean_link());

    NetServerConfig server_config;
    server_config.port = 7110;
    server_config.session_hash = kSessionHash;
    NetServer server(std::move(server_transport), server_config);
    REQUIRE(server.start());

    NetClientConfig client_config;
    client_config.session_hash = kSessionHash;
    NetClient client(std::move(client_transport), client_config);
    REQUIRE(client.connect(TransportAddress::loopback(7110), 0));

    for (u64 now = 0; now <= 2'000'000ull &&
                     (client.state() != HandshakeState::Active ||
                      server.active_peers().empty());
         now += 1000ull) {
        pump(server, client, now);
    }

    CHECK(client.state() == HandshakeState::Active);
    const std::vector<NetConnectionId> active = server.active_peers();
    REQUIRE(active.size() == 1u);
    CHECK(server.peer(active[0]).state == HandshakeState::Active);
    CHECK(handshake_wire_rejections() == 0u);
    CHECK(wire_warning_lines() == 0u);
}

TEST_CASE(net_handshake_wire_guard_rejects_unknown_type_before_active) {
    WireGuardScope guard(true);
    SilentServerClient harness(7111);
    REQUIRE(harness.ready);

    const std::vector<u8> bad_type = {0xFFu};
    REQUIRE(harness.server->send(harness.server_connection, ChannelId::Reliable,
                                 reliable_datagram(1u, bad_type)));
    harness.client->poll(1000);

    CHECK(harness.client->state() == HandshakeState::Rejected);
    CHECK(harness.client->rejection() == HandshakeRejectReason::ProtocolError);
    CHECK(handshake_wire_rejections() == 1u);
    CHECK(wire_warning_lines() == 1u);
    CHECK(handshake_wire_warning_episodes() == 1u);

    // A second refusal in the same episode increments the counter but does not
    // emit another warning: the one-shot latch stays closed until reset.
    REQUIRE(harness.server->send(harness.server_connection, ChannelId::Reliable,
                                 reliable_datagram(2u, bad_type)));
    harness.client->poll(2000);
    CHECK(handshake_wire_rejections() == 2u);
    CHECK(wire_warning_lines() == 1u);
    CHECK(handshake_wire_warning_episodes() == 1u);
}

TEST_CASE(net_handshake_wire_guard_refuses_type_only_payload_before_decode) {
    WireGuardScope guard(true);
    SilentServerClient harness(7112);
    REQUIRE(harness.ready);

    // A single byte naming a server-only handshake type. The guard rejects it
    // in the client's Connecting phase; no decode_* call may see the payload.
    const std::vector<u8> type_only = {static_cast<u8>(NetMessageType::Hello)};
    REQUIRE(harness.server->send(harness.server_connection, ChannelId::Reliable,
                                 reliable_datagram(1u, type_only)));
    harness.client->poll(1000);

    CHECK(handshake_wire_rejections() == 1u);
    CHECK(handshake_decoder_invocations() == 0u);
    CHECK(harness.client->state() == HandshakeState::Rejected);
}

TEST_CASE(net_handshake_wire_guard_reader_error_uses_same_rejection) {
    WireGuardScope guard(true);

    // Loopback never delivers a zero-length message to a handler (both the
    // reliable and unreliable delivery paths drop it), so exercise the shared
    // guard's BitReader-error branch at its public seam.
    const HandshakeWireVerdict verdict =
        check_handshake_wire_type({}, HandshakeWireRole::Client, HandshakeState::Connecting);
    CHECK(verdict.check == HandshakeWireCheck::ReadError);
    CHECK(handshake_wire_rejection(verdict.check) == HandshakeRejectReason::ProtocolError);
    CHECK(handshake_wire_rejections() == 1u);
    CHECK(handshake_wire_warning_episodes() == 1u);
    CHECK(wire_warning_lines() == 1u);
    CHECK(handshake_decoder_invocations() == 0u);
}

TEST_CASE(net_handshake_wire_guard_off_keeps_silent_drop) {
    WireGuardScope guard(false);
    SilentServerClient harness(7113);
    REQUIRE(harness.ready);

    const std::vector<u8> bad_type = {0xFFu};
    REQUIRE(harness.server->send(harness.server_connection, ChannelId::Reliable,
                                 reliable_datagram(1u, bad_type)));
    harness.client->poll(1000);

    CHECK(harness.client->state() == HandshakeState::Connecting);
    CHECK(harness.client->rejection() == HandshakeRejectReason::None);
    CHECK(handshake_wire_rejections() == 0u);
    CHECK(wire_warning_lines() == 0u);
    CHECK(handshake_decoder_invocations() == 0u);
}

TEST_CASE(net_handshake_wire_guard_leaves_active_payloads_queued) {
    WireGuardScope guard(true);
    LoopbackNetwork network(33u);
    auto server_transport = network.create_transport(clean_link());
    auto client_transport = network.create_transport(clean_link());

    NetServerConfig server_config;
    server_config.port = 7114;
    server_config.session_hash = kSessionHash;
    NetServer server(std::move(server_transport), server_config);
    REQUIRE(server.start());

    NetClientConfig client_config;
    client_config.session_hash = kSessionHash;
    NetClient client(std::move(client_transport), client_config);
    REQUIRE(client.connect(TransportAddress::loopback(7114), 0));

    for (u64 now = 0; now <= 2'000'000ull &&
                     (client.state() != HandshakeState::Active ||
                      server.active_peers().empty());
         now += 1000ull) {
        pump(server, client, now);
    }
    REQUIRE(client.state() == HandshakeState::Active);
    const std::vector<NetConnectionId> active = server.active_peers();
    REQUIRE(active.size() == 1u);
    const NetConnectionId server_connection = active[0];

    // The first byte is a handshake type byte, but after Active it is ordinary
    // application data and must reach the server's pending queue untouched.
    const std::vector<u8> application = {static_cast<u8>(NetMessageType::Challenge), 9u, 9u};
    REQUIRE(client.transport().send(client.connection_id(), ChannelId::Unreliable,
                                    unreliable_datagram(5000u, application)));
    server.poll(2'100'000ull);

    ServerMessage received;
    bool queued = false;
    while (server.receive(received)) {
        if (received.connection == server_connection && received.message.payload == application) {
            queued = true;
        }
    }
    CHECK(queued);
    CHECK(handshake_wire_rejections() == 0u);
    CHECK(wire_warning_lines() == 0u);
}

// --- Opt-in size-envelope guard, at the handshake
// message boundary; see the block in) ---

TEST_CASE(net_handshake_size_guard_off_keeps_legacy_bytes) {
    SizeGuardScope guard(false);
    LoopbackNetwork network(40u);
    auto server_transport = network.create_transport(clean_link());
    auto client_transport = network.create_transport(clean_link());

    NetServerConfig server_config;
    server_config.port = 7120;
    server_config.session_hash = kSessionHash;
    NetServer server(std::move(server_transport), server_config);
    REQUIRE(server.start());

    NetClientConfig client_config;
    client_config.session_hash = kSessionHash;
    client_config.build_id = 77u;
    client_config.content_hash = 88u;
    NetClient client(std::move(client_transport), client_config);
    REQUIRE(client.connect(TransportAddress::loopback(7120), 0));

    for (u64 now = 0; now <= 2'000'000ull &&
                     (client.state() != HandshakeState::Active || server.active_peers().empty());
         now += 1000ull) {
        pump(server, client, now);
    }
    CHECK(client.state() == HandshakeState::Active);
    const std::vector<NetConnectionId> active = server.active_peers();
    REQUIRE(active.size() == 1u);
    CHECK(server.peer(active[0]).state == HandshakeState::Active);

    // The receive queue must be identical: a post-handshake ping reaches the
    // server untouched, with no envelope framing on the wire.
    const std::vector<u8> ping = {0x40u, 2u, 3u, 4u};
    REQUIRE(client.send_reliable(ping, 2'100'000ull));
    bool delivered = false;
    for (u64 now = 2'100'000ull; now <= 2'500'000ull && !delivered; now += 1000ull) {
        pump(server, client, now);
        ServerMessage message;
        while (server.receive(message)) {
            if (message.connection == active[0] && message.message.payload == ping) {
                delivered = true;
            }
        }
    }
    CHECK(delivered);
    CHECK(handshake_wire_rejections() == 0u);
    CHECK(handshake_size_invalid_rejections() == 0u);
    CHECK(handshake_size_bitstream_errors() == 0u);
    CHECK(handshake_size_handler_invocations() == 0u);
    CHECK(handshake_size_queued() == 0u);
    CHECK(handshake_size_seek_backwards() == 0u);
    CHECK(handshake_size_warning_episodes() == 0u);
    CHECK(size_warning_lines() == 0u);
}

TEST_CASE(net_handshake_size_guard_valid_envelope_reaches_active) {
    SizeGuardScope guard(true);
    LoopbackNetwork network(41u);
    auto server_transport = network.create_transport(clean_link());
    auto client_transport = network.create_transport(clean_link());

    NetServerConfig server_config;
    server_config.port = 7121;
    server_config.session_hash = kSessionHash;
    NetServer server(std::move(server_transport), server_config);
    REQUIRE(server.start());

    NetClientConfig client_config;
    client_config.session_hash = kSessionHash;
    client_config.content_hash = 88u;
    NetClient client(std::move(client_transport), client_config);
    REQUIRE(client.connect(TransportAddress::loopback(7121), 0));

    for (u64 now = 0; now <= 2'000'000ull &&
                     (client.state() != HandshakeState::Active || server.active_peers().empty());
         now += 1000ull) {
        pump(server, client, now);
    }

    CHECK(client.state() == HandshakeState::Active);
    const std::vector<NetConnectionId> active = server.active_peers();
    REQUIRE(active.size() == 1u);
    CHECK(server.peer(active[0]).state == HandshakeState::Active);
    CHECK(handshake_size_invalid_rejections() == 0u);
    CHECK(handshake_size_bitstream_errors() == 0u);
    CHECK(handshake_size_handler_invocations() > 0u);
    CHECK(handshake_size_queued() > 0u);
    CHECK(handshake_size_seek_backwards() == 0u);
    CHECK(size_warning_lines() == 0u);
}

TEST_CASE(net_handshake_size_guard_rejects_size_not_larger_than_header) {
    SizeGuardScope guard(true);
    SilentServerClient harness(7122);
    REQUIRE(harness.ready);

    // total_size = 2 <= the 3-byte header: the reader already passed the
    // declared end, so this must be refused before any decode_* call.
    const std::vector<u8> payload = {static_cast<u8>(NetMessageType::Challenge), 0x02u, 0x00u};
    REQUIRE(harness.server->send(harness.server_connection, ChannelId::Reliable,
                                 reliable_datagram(1u, payload)));
    harness.client->poll(1000);

    CHECK(handshake_size_invalid_rejections() == 1u);
    CHECK(handshake_decoder_invocations() == 0u);
    CHECK(handshake_size_handler_invocations() == 0u);
    CHECK(handshake_size_queued() == 0u);
    CHECK(handshake_size_seek_backwards() == 0u);
    CHECK(harness.client->state() == HandshakeState::Connecting);
}

TEST_CASE(net_handshake_size_guard_rejects_size_past_available_bytes) {
    SizeGuardScope guard(true);
    SilentServerClient harness(7123);
    REQUIRE(harness.ready);

    // total_size (0x7FFF) far exceeds the 3 bytes actually present.
    const std::vector<u8> payload = {static_cast<u8>(NetMessageType::Challenge), 0xFFu, 0x7Fu};
    for (u32 sequence = 1u; sequence <= 2u; ++sequence) {
        REQUIRE(harness.server->send(harness.server_connection, ChannelId::Reliable,
                                     reliable_datagram(sequence, payload)));
        harness.client->poll(1000u * sequence);
    }

    CHECK(handshake_size_invalid_rejections() == 2u);
    CHECK(handshake_size_queued() == 0u);
    CHECK(handshake_size_handler_invocations() == 0u);
    CHECK(handshake_decoder_invocations() == 0u);
    CHECK(harness.client->state() == HandshakeState::Connecting);
}

TEST_CASE(net_handshake_size_guard_classifies_reader_past_declared_end) {
    SizeGuardScope guard(true);

    // Unsupported type (0xFF) plus a declared size of 2 (<= the 3-byte header):
    // classify as invalid_value, clear the type, and never seek backwards.
    const std::vector<u8> payload = {0xFFu, 0x02u, 0x00u};
    const HandshakeSizeVerdict verdict =
        check_handshake_size_envelope(payload, HandshakeWireRole::Client,
                                      HandshakeState::Connecting);
    CHECK(verdict.check == HandshakeSizeCheck::InvalidValue);
    CHECK(verdict.reader_past_declared_end);
    CHECK(verdict.type_byte == 0u);
    CHECK(handshake_size_invalid_rejections() == 1u);
    CHECK(handshake_size_seek_backwards() == 0u);
    CHECK(handshake_size_handler_invocations() == 0u);
    CHECK(handshake_size_queued() == 0u);
}

TEST_CASE(net_handshake_size_guard_short_read_clears_type_without_handler) {
    SizeGuardScope guard(true);
    SilentServerClient harness(7124);
    REQUIRE(harness.ready);

    // One byte cannot supply the type + u16 size header: a short read takes the
    // bitstream-error path, clears the decoded type and runs no handler.
    const std::vector<u8> short_payload = {static_cast<u8>(NetMessageType::Challenge)};
    REQUIRE(harness.server->send(harness.server_connection, ChannelId::Reliable,
                                 reliable_datagram(1u, short_payload)));
    harness.client->poll(1000);

    CHECK(handshake_size_bitstream_errors() == 1u);
    CHECK(handshake_size_invalid_rejections() == 0u);
    CHECK(handshake_size_handler_invocations() == 0u);
    CHECK(handshake_decoder_invocations() == 0u);

    const HandshakeSizeVerdict verdict =
        check_handshake_size_envelope(short_payload, HandshakeWireRole::Client,
                                      HandshakeState::Connecting);
    CHECK(verdict.check == HandshakeSizeCheck::BitstreamError);
    CHECK(verdict.type_byte == 0u);
}

TEST_CASE(net_handshake_size_guard_one_warning_per_rejection_episode) {
    SizeGuardScope guard(true);
    SilentServerClient harness(7125);
    REQUIRE(harness.ready);

    const std::vector<u8> payload = {static_cast<u8>(NetMessageType::Challenge), 0xFFu, 0x7Fu};
    for (u32 sequence = 1u; sequence <= 3u; ++sequence) {
        REQUIRE(harness.server->send(harness.server_connection, ChannelId::Reliable,
                                     reliable_datagram(sequence, payload)));
        harness.client->poll(1000u * sequence);
    }
    CHECK(handshake_size_invalid_rejections() == 3u);
    CHECK(size_warning_lines() == 1u);
    CHECK(handshake_size_warning_episodes() == 1u);

    // Clearing only the latch opens a new episode without zeroing the counter.
    clear_handshake_size_warning_latch();
    for (u32 sequence = 4u; sequence <= 5u; ++sequence) {
        REQUIRE(harness.server->send(harness.server_connection, ChannelId::Reliable,
                                     reliable_datagram(sequence, payload)));
        harness.client->poll(1000u * sequence);
    }
    CHECK(handshake_size_invalid_rejections() == 5u);
    CHECK(size_warning_lines() == 2u);
    CHECK(handshake_size_warning_episodes() == 2u);
}
