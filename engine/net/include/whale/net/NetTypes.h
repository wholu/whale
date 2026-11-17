#pragma once

#include "whale/core/Config.h"

namespace whale::net {

using NetConnectionId = u32;
inline constexpr NetConnectionId kInvalidConnection = 0;

// Stable wire identity. Entity handles are local and recycle; NetId never
// appears in a scene header and is allocated by the server for one session.
struct NetId {
    u32 slot = 0;
    u32 generation = 0;

    constexpr NetId() = default;
    constexpr NetId(u32 slot_value, u32 generation_value)
        : slot(slot_value & 0xFFFFFu), generation(generation_value & 0xFFFu) {}

    [[nodiscard]] constexpr bool valid() const { return slot != 0u; }
};

inline constexpr u32 kNetIdSlotBits = 20;
inline constexpr u32 kNetIdGenerationBits = 12;
inline constexpr u32 kNetIdSlotMask = (1u << kNetIdSlotBits) - 1u;
inline constexpr u32 kNetIdGenerationMask = (1u << kNetIdGenerationBits) - 1u;
inline constexpr NetId kInvalidNetId{};

[[nodiscard]] constexpr u32 pack_net_id(NetId id) {
    return (id.slot & kNetIdSlotMask) | ((id.generation & kNetIdGenerationMask) << kNetIdSlotBits);
}

[[nodiscard]] constexpr NetId unpack_net_id(u32 packed) {
    return NetId(packed & kNetIdSlotMask, (packed >> kNetIdSlotBits) & kNetIdGenerationMask);
}

[[nodiscard]] constexpr bool operator==(NetId lhs, NetId rhs) {
    return pack_net_id(lhs) == pack_net_id(rhs);
}

[[nodiscard]] constexpr bool operator!=(NetId lhs, NetId rhs) { return !(lhs == rhs); }

[[nodiscard]] constexpr bool operator<(NetId lhs, NetId rhs) {
    return pack_net_id(lhs) < pack_net_id(rhs);
}

// A transport address. Loopback uses 127.0.0.1 plus a logical port; a real
// backend maps the same value onto an IPv4 sockaddr.
struct TransportAddress {
    u32 host = 0;
    u16 port = 0;

    constexpr TransportAddress() = default;
    constexpr TransportAddress(u32 host_value, u16 port_value)
        : host(host_value), port(port_value) {}

    [[nodiscard]] static constexpr TransportAddress loopback(u16 port_value) {
        return TransportAddress(0x7F000001u, port_value);
    }

    [[nodiscard]] constexpr bool valid() const { return port != 0u; }
};

[[nodiscard]] constexpr bool operator==(const TransportAddress& lhs, const TransportAddress& rhs) {
    return lhs.host == rhs.host && lhs.port == rhs.port;
}

[[nodiscard]] constexpr bool operator!=(const TransportAddress& lhs, const TransportAddress& rhs) {
    return !(lhs == rhs);
}

// Lane 0 is reliable-ordered (handshake, spawn/despawn, reliable RPC).
// Lane 1 is unreliable-sequenced (snapshots, acks, cosmetic messages).
enum class ChannelId : u8 {
    Reliable = 0,
    Unreliable = 1,
};

inline constexpr u8 kChannelCount = 2;

[[nodiscard]] constexpr bool channel_valid(u8 channel) { return channel < kChannelCount; }

enum class NetMessageType : u8 {
    Hello = 1,
    Challenge = 2,
    Auth = 3,
    Welcome = 4,
    Ready = 5,
    Reject = 6,
    Snapshot = 20,
    SnapshotAck = 21,
    ResyncRequest = 22,
    Wake = 23,
};

} // namespace whale::net
