#pragma once

#include "whale/core/Config.h"
#include "whale/net/NetConnection.h"
#include "whale/net/NetHandshake.h"
#include "whale/net/NetTransport.h"

#include <deque>
#include <memory>

namespace whale::net {

struct NetClientConfig {
    u32 session_hash = 0;
    u32 build_id = 0;
    u32 content_hash = 0;
    u64 nonce_seed = 1;
    u64 handshake_timeout_us = kHandshakeTimeoutUs;
};

class NetClient {
public:
    NetClient(std::unique_ptr<INetTransport> transport, NetClientConfig config);
    ~NetClient() = default;

    NetClient(const NetClient&) = delete;
    NetClient& operator=(const NetClient&) = delete;

    [[nodiscard]] bool connect(const TransportAddress& remote, u64 now_us);
    void disconnect(u64 now_us);
    void poll(u64 now_us);

    [[nodiscard]] HandshakeState state() const noexcept { return state_; }
    [[nodiscard]] HandshakeRejectReason rejection() const noexcept { return rejection_; }
    [[nodiscard]] u32 rejection_hash() const noexcept { return rejection_hash_; }
    [[nodiscard]] u32 player_id() const noexcept { return player_id_; }
    [[nodiscard]] NetConnectionId connection_id() const noexcept;

    [[nodiscard]] bool send_reliable(std::span<const u8> payload, u64 now_us);
    [[nodiscard]] bool send_unreliable(std::span<const u8> payload, u64 now_us);
    [[nodiscard]] bool receive(NetMessage& message);

    [[nodiscard]] INetTransport& transport() noexcept { return *transport_; }
    [[nodiscard]] NetConnection* connection() noexcept { return connection_.get(); }
    [[nodiscard]] const NetConnection* connection() const noexcept { return connection_.get(); }

private:
    void process_message(const NetMessage& message, u64 now_us);

    std::unique_ptr<INetTransport> transport_;
    NetClientConfig config_{};
    std::unique_ptr<NetConnection> connection_;
    NetConnectionId connection_id_ = kInvalidConnection;
    HandshakeState state_ = HandshakeState::Idle;
    HandshakeRejectReason rejection_ = HandshakeRejectReason::None;
    u32 rejection_hash_ = 0;
    u32 player_id_ = 0;
    u64 client_nonce_ = 0;
    u64 server_nonce_ = 0;
    u64 connect_time_us_ = 0;
    std::deque<NetMessage> pending_;
};

} // namespace whale::net
