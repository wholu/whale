#include "whale/net/NetPacket.h"

#include "whale/net/NetBitStream.h"

namespace whale::net {

std::vector<u8> encode_packet(const PacketHeader& header, std::span<const u8> payload) {
    BitWriter writer;
    writer.write_u32(header.magic);
    writer.write_u16(header.version);
    writer.write_u16(header.flags);
    writer.write_u32(header.protocol_hash);
    writer.write_u32(header.sequence);
    writer.write_u32(header.ack);
    writer.write_u32(header.ack_bits);
    writer.write_u32(header.reliable_seq);
    writer.write_u8(header.channel);
    writer.write_u8(header.reserved);
    writer.write_bytes(payload);

    std::vector<u8> bytes = writer.take();
    WHALE_ASSERT(bytes.size() <= kMaxPacketBytes, "packet exceeds maximum packet size");
    return bytes;
}

bool decode_packet(std::span<const u8> datagram,
                   PacketHeader& header,
                   std::span<const u8>& payload,
                   PacketDecodeError* error) {
    payload = {};
    if (error != nullptr) {
        *error = PacketDecodeError::None;
    }
    if (datagram.size() < kPacketHeaderSize) {
        if (error != nullptr) {
            *error = PacketDecodeError::TooShort;
        }
        return false;
    }

    BitReader reader(datagram);
    if (!reader.read_u32(header.magic) || !reader.read_u16(header.version) ||
        !reader.read_u16(header.flags) || !reader.read_u32(header.protocol_hash) ||
        !reader.read_u32(header.sequence) || !reader.read_u32(header.ack) ||
        !reader.read_u32(header.ack_bits) || !reader.read_u32(header.reliable_seq) ||
        !reader.read_u8(header.channel) || !reader.read_u8(header.reserved)) {
        if (error != nullptr) {
            *error = PacketDecodeError::TooShort;
        }
        return false;
    }

    if (header.magic != kNetMagic) {
        if (error != nullptr) {
            *error = PacketDecodeError::BadMagic;
        }
        return false;
    }
    if (header.version != kNetProtocolVersion) {
        if (error != nullptr) {
            *error = PacketDecodeError::BadVersion;
        }
        return false;
    }
    if (header.protocol_hash != kNetProtocolHash) {
        if (error != nullptr) {
            *error = PacketDecodeError::BadProtocolHash;
        }
        return false;
    }
    if (!channel_valid(header.channel)) {
        if (error != nullptr) {
            *error = PacketDecodeError::BadChannel;
        }
        return false;
    }
    if (header.reserved != 0u) {
        if (error != nullptr) {
            *error = PacketDecodeError::BadReserved;
        }
        return false;
    }

    payload = datagram.subspan(reader.offset());
    return true;
}

} // namespace whale::net
