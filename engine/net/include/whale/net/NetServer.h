#pragma once

#include "whale/core/Config.h"
#include "whale/net/NetConnection.h"
#include "whale/net/NetHandshake.h"
#include "whale/net/NetTransport.h"

#include <deque>
#include <map>
#include <memory>
#include <vector>

namespace whale::net {

struct NetServerConfig {
    u16 port = 0;
    u32 session_hash = 0;
    u32 max_clients = 8;
    u64 handshake_timeout_us = kHandshakeTimeoutUs;
    // Silence budget for an Active peer. A peer that stops sending anything
    // (crash, power loss, or a silent network path the transport cannot
    // detect) keeps occupying a client slot forever without this. 0 disables
    // the idle check; the transport is then responsible for disconnects.
    u64 idle_timeout_us = 30'000'000;
    u64 nonce_seed = 1;
};

struct NetServerPeer {
    NetConnectionId connection = kInvalidConnection;
    HandshakeState state = HandshakeState::Idle;
    u32 player_id = 0;
    u64 connected_at_us = 0;
    HandshakeRejectReason rejection = HandshakeRejectReason::None;
};

struct ServerMessage {
    NetConnectionId connection = kInvalidConnection;
    NetMessage message{};
};

class NetServer {
public:
    NetServer(std::unique_ptr<INetTransport> transport, NetServerConfig config);
    ~NetServer() = default;

    NetServer(const NetServer&) = delete;
    NetServer& operator=(const NetServer&) = delete;

    [[nodiscard]] bool start();
    void stop(u64 now_us);
    void poll(u64 now_us);

    [[nodiscard]] NetServerPeer peer(NetConnectionId connection) const;
    [[nodiscard]] std::vector<NetServerPeer> peers() const;
    [[nodiscard]] std::vector<NetConnectionId> active_peers() const;

    [[nodiscard]] bool send_reliable(NetConnectionId connection,
                                     std::span<const u8> payload,
                                     u64 now_us);
    [[nodiscard]] bool send_unreliable(NetConnectionId connection,
                                       std::span<const u8> payload,
                                       u64 now_us);
    [[nodiscard]] bool receive(ServerMessage& message);

    [[nodiscard]] INetTransport& transport() noexcept { return *transport_; }
    [[nodiscard]] NetConnection* connection(NetConnectionId connection);
    [[nodiscard]] const NetConnection* connection(NetConnectionId connection) const;

private:
    struct Peer {
        NetConnectionId connection = kInvalidConnection;
        std::unique_ptr<NetConnection> channel;
        HandshakeState state = HandshakeState::Idle;
        HandshakeRejectReason rejection = HandshakeRejectReason::None;
        u32 player_id = 0;
        u64 connected_at_us = 0;
        u64 last_activity_us = 0;
        u64 client_nonce = 0;
        u64 server_nonce = 0;
        std::deque<NetMessage> pending;
    };

    void handle_event(const TransportEvent& event, u64 now_us);
    void process_message(Peer& peer, const NetMessage& message, u64 now_us);
    void send_reject(Peer& peer, HandshakeRejectReason reason, u64 now_us);

    std::unique_ptr<INetTransport> transport_;
    NetServerConfig config_{};
    std::map<NetConnectionId, Peer> peers_;
    u32 next_player_id_ = 1;
    bool started_ = false;
};

} // namespace whale::net
