#include "whale/net/NetBitStream.h"
#include "whale/net/NetPacket.h"

#include "test_framework.h"

#include <cstring>
#include <vector>

namespace {

using namespace whale;
using namespace whale::net;

void patch_u16(std::vector<u8>& bytes, usize offset, u16 value) {
    bytes[offset + 0] = static_cast<u8>(value);
    bytes[offset + 1] = static_cast<u8>(value >> 8);
}

void patch_u32(std::vector<u8>& bytes, usize offset, u32 value) {
    bytes[offset + 0] = static_cast<u8>(value);
    bytes[offset + 1] = static_cast<u8>(value >> 8);
    bytes[offset + 2] = static_cast<u8>(value >> 16);
    bytes[offset + 3] = static_cast<u8>(value >> 24);
}

} // namespace

TEST_CASE(net_bitstream_roundtrip_and_bounds) {
    BitWriter writer;
    writer.write_u8(0x12u);
    writer.write_u16(0xBEEFu);
    writer.write_u32(0xDEADBEEFu);
    writer.write_u64(0x0123456789ABCDEFull);
    writer.write_i16(-1234);
    writer.write_i32(-987654);
    writer.write_varint(0u);
    writer.write_varint(127u);
    writer.write_varint(128u);
    writer.write_varint(0xFFFFFFFFu);
    writer.write_varint64(0xFFFFFFFFFFFFFFFFull);
    const u8 raw[3] = {1u, 2u, 3u};
    writer.write_bytes(raw, 3);

    const std::vector<u8> bytes = writer.take();
    BitReader reader(std::span<const u8>(bytes.data(), bytes.size()));

    u8 u8_value = 0;
    u16 u16_value = 0;
    u32 u32_value = 0;
    u64 u64_value = 0;
    i16 i16_value = 0;
    i32 i32_value = 0;
    CHECK(reader.read_u8(u8_value) && u8_value == 0x12u);
    CHECK(reader.read_u16(u16_value) && u16_value == 0xBEEFu);
    CHECK(reader.read_u32(u32_value) && u32_value == 0xDEADBEEFu);
    CHECK(reader.read_u64(u64_value) && u64_value == 0x0123456789ABCDEFull);
    CHECK(reader.read_i16(i16_value) && i16_value == -1234);
    CHECK(reader.read_i32(i32_value) && i32_value == -987654);

    u32 varint = 1;
    CHECK(reader.read_varint(varint) && varint == 0u);
    CHECK(reader.read_varint(varint) && varint == 127u);
    CHECK(reader.read_varint(varint) && varint == 128u);
    CHECK(reader.read_varint(varint) && varint == 0xFFFFFFFFu);
    u64 varint64 = 0;
    CHECK(reader.read_varint64(varint64) && varint64 == 0xFFFFFFFFFFFFFFFFull);

    std::vector<u8> read_raw(3);
    CHECK(reader.read_bytes(read_raw) && read_raw[0] == 1u && read_raw[2] == 3u);
    CHECK(reader.ok());
    CHECK(reader.at_end());

    BitReader truncated(std::span<const u8>(bytes.data(), 2));
    CHECK(!truncated.read_u32(u32_value));
    CHECK(!truncated.ok());

    const std::vector<u8> bad_varint = {0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x1Fu};
    BitReader bad(std::span<const u8>(bad_varint.data(), bad_varint.size()));
    CHECK(!bad.read_varint(varint));
    CHECK(!bad.ok());

    BitReader trailing(std::span<const u8>(bytes.data(), bytes.size()));
    CHECK(trailing.read_u8(u8_value));
    CHECK(!trailing.at_end());
}

TEST_CASE(net_packet_header_roundtrip_and_rejection) {
    PacketHeader header;
    header.flags = static_cast<u16>(PacketFlag::Reliable);
    header.sequence = 17u;
    header.ack = 42u;
    header.ack_bits = 0xA5A5A5A5u;
    header.reliable_seq = 9u;
    header.channel = static_cast<u8>(ChannelId::Reliable);

    const u8 payload_bytes[4] = {9u, 8u, 7u, 6u};
    const std::vector<u8> encoded =
        encode_packet(header, std::span<const u8>(payload_bytes, 4));
    REQUIRE(encoded.size() == kPacketHeaderSize + 4);

    PacketHeader decoded;
    std::span<const u8> payload;
    PacketDecodeError error = PacketDecodeError::None;
    REQUIRE(decode_packet(std::span<const u8>(encoded.data(), encoded.size()), decoded,
                          payload, &error));
    CHECK(error == PacketDecodeError::None);
    CHECK(decoded.magic == kNetMagic);
    CHECK(decoded.version == kNetProtocolVersion);
    CHECK(decoded.flags == static_cast<u16>(PacketFlag::Reliable));
    CHECK(decoded.protocol_hash == kNetProtocolHash);
    CHECK(decoded.sequence == 17u);
    CHECK(decoded.ack == 42u);
    CHECK(decoded.ack_bits == 0xA5A5A5A5u);
    CHECK(decoded.reliable_seq == 9u);
    CHECK(decoded.channel == static_cast<u8>(ChannelId::Reliable));
    REQUIRE(payload.size() == 4u);
    CHECK(payload[0] == 9u && payload[3] == 6u);

    {
        std::vector<u8> bad_magic = encoded;
        patch_u32(bad_magic, 0, 0x12345678u);
        CHECK(!decode_packet(std::span<const u8>(bad_magic.data(), bad_magic.size()), decoded,
                             payload, &error));
        CHECK(error == PacketDecodeError::BadMagic);
    }
    {
        std::vector<u8> bad_version = encoded;
        patch_u16(bad_version, 4, static_cast<u16>(kNetProtocolVersion + 1u));
        CHECK(!decode_packet(std::span<const u8>(bad_version.data(), bad_version.size()), decoded,
                             payload, &error));
        CHECK(error == PacketDecodeError::BadVersion);
    }
    {
        std::vector<u8> bad_hash = encoded;
        patch_u32(bad_hash, 8, kNetProtocolHash ^ 1u);
        CHECK(!decode_packet(std::span<const u8>(bad_hash.data(), bad_hash.size()), decoded,
                             payload, &error));
        CHECK(error == PacketDecodeError::BadProtocolHash);
    }
    {
        std::vector<u8> bad_channel = encoded;
        bad_channel[28] = 9u;
        CHECK(!decode_packet(std::span<const u8>(bad_channel.data(), bad_channel.size()), decoded,
                             payload, &error));
        CHECK(error == PacketDecodeError::BadChannel);
    }
    {
        CHECK(!decode_packet(std::span<const u8>(encoded.data(), kPacketHeaderSize - 1u), decoded,
                             payload, &error));
        CHECK(error == PacketDecodeError::TooShort);
    }
}
