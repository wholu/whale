#pragma once

#include "whale/core/Config.h"
#include "whale/net/NetConfig.h"
#include "whale/net/NetTypes.h"

#include <span>
#include <vector>

namespace whale::net {

enum class TransportEventType : u8 {
    Connected = 0,
    Disconnected = 1,
    Message = 2,
};

struct TransportEvent {
    TransportEventType type = TransportEventType::Message;
    NetConnectionId connection = kInvalidConnection;
    TransportAddress remote{};
    ChannelId channel = ChannelId::Unreliable;
    std::vector<u8> data;
};

struct TransportStats {
    u64 bytes_sent = 0;
    u64 bytes_received = 0;
    u64 packets_sent = 0;
    u64 packets_received = 0;
    u64 packets_dropped = 0;
    u64 packets_duplicated = 0;
    u64 packets_too_large = 0;
};

// Datagram transport boundary. Implementations never block; poll() advances a
// caller-supplied virtual clock, and receive() drains queued events.
class INetTransport {
public:
    virtual ~INetTransport() = default;

    [[nodiscard]] virtual bool listen(u16 port) = 0;
    [[nodiscard]] virtual NetConnectionId connect(const TransportAddress& remote) = 0;
    virtual void disconnect(NetConnectionId connection) = 0;

    [[nodiscard]] virtual bool send(NetConnectionId connection,
                                    ChannelId channel,
                                    std::span<const u8> bytes) = 0;

    virtual void poll(u64 now_us) = 0;
    [[nodiscard]] virtual bool receive(TransportEvent& event) = 0;

    [[nodiscard]] virtual TransportAddress local_address() const = 0;
    [[nodiscard]] virtual const TransportStats& stats() const = 0;
};

} // namespace whale::net
