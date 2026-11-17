#pragma once

#include "whale/core/Config.h"
#include "whale/net/NetConfig.h"
#include "whale/net/NetTypes.h"

#include <span>
#include <vector>

namespace whale::net {

enum class PacketFlag : u16 {
    None = 0,
    Reliable = 1u << 0,
    AckOnly = 1u << 1,
};

[[nodiscard]] constexpr u16 operator|(PacketFlag lhs, PacketFlag rhs) {
    return static_cast<u16>(lhs) | static_cast<u16>(rhs);
}

[[nodiscard]] constexpr bool has_flag(u16 flags, PacketFlag flag) {
    return (flags & static_cast<u16>(flag)) != 0u;
}

// Fixed 30-byte header. `ack`/`ack_bits` acknowledge the peer's reliable
// channel: bit i of ack_bits (0..31) covers sequence ack-1-i. `sequence` is the
// packet's unreliable-sequenced number. A reliable packet also carries its
// reliable-ordered sequence in `reliable_seq`; 0 means unreliable.
struct PacketHeader {
    u32 magic = kNetMagic;
    u16 version = kNetProtocolVersion;
    u16 flags = 0;
    u32 protocol_hash = kNetProtocolHash;
    u32 sequence = 0;
    u32 ack = 0;
    u32 ack_bits = 0;
    u32 reliable_seq = 0;
    u8 channel = static_cast<u8>(ChannelId::Unreliable);
    u8 reserved = 0;
};

enum class PacketDecodeError : u8 {
    None = 0,
    TooShort,
    BadMagic,
    BadVersion,
    BadProtocolHash,
    BadChannel,
    BadReserved,
};

[[nodiscard]] std::vector<u8> encode_packet(const PacketHeader& header,
                                            std::span<const u8> payload);

// Decodes a datagram. `payload` is a view into `datagram`. Any decode failure
// leaves `payload` empty and reports the reason for counters and tests.
bool decode_packet(std::span<const u8> datagram,
                   PacketHeader& header,
                   std::span<const u8>& payload,
                   PacketDecodeError* error = nullptr);

} // namespace whale::net
