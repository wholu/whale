#pragma once

#include "whale/core/Config.h"

namespace whale::net {

// Wire protocol v1 constants. The wire protocol hash is intentionally separate
// from the session/schema hash carried in the handshake: two peers with the
// same packet layout can still reject each other at the application layer.
inline constexpr u32 kNetMagic = 0x504C4857; // "WHLP" little-endian
inline constexpr u16 kNetProtocolVersion = 1;
inline constexpr u32 kNetProtocolHash = 0x6E657431u; // "net1"

inline constexpr usize kPacketHeaderSize = 30;
inline constexpr usize kDefaultMtu = 1200;
inline constexpr usize kDefaultSnapshotPayload = 1100;
inline constexpr usize kMaxPacketBytes = 4096;

inline constexpr u32 kSimulationHz = 60;
inline constexpr u32 kSnapshotHz = 30;

inline constexpr u32 kAckHistoryBits = 32;
inline constexpr u32 kReliableBacklogLimit = 512;
// The application-facing delivery queue gets the same budget as the protocol
// buffers: a peer (or a stalled consumer) can otherwise grow `received_` and
// `Peer::pending` without limit. Full means drop-oldest, with the drop counted.
inline constexpr u32 kReceivedBacklogLimit = 512;
inline constexpr u32 kInitialCongestionWindow = 16;
inline constexpr u32 kMinCongestionWindow = 4;
inline constexpr u32 kMaxCongestionWindow = 128;

inline constexpr u64 kInitialSrttUs = 50'000;
inline constexpr u64 kInitialRttVarUs = 25'000;
inline constexpr u64 kInitialRtoUs = 250'000;
inline constexpr u64 kMinRtoUs = 100'000;
inline constexpr u64 kMaxRtoUs = 2'000'000;
inline constexpr u64 kAckDelayUs = 5'000;
inline constexpr u64 kHandshakeTimeoutUs = 3'000'000;

inline constexpr u32 kBaselineRingSize = 32;
inline constexpr u32 kUnknownNetIdRetention = 0; // queued resync lands in N1


// this is, not copied. Whale has no -style cvar/console,
// so the margin lives in a per-connection config field instead. No packet
// header/layout/serialized-format constant below changes: this is a pure send
// gate, and margin == 0 leaves every send path byte-identical to v1.
//
// Whale packet sequences are 32-bit, so the wrap-safety half is 2^31. the reference's
// "sequence length" is the width of the tracked sequence history; Whale's
// cumulative-ack history is kAckHistoryBits wide, so that width is reused.
// The safety rule is `sequence_length + 1 + margin < SeqNumberHalf`: staying
// strictly below half keeps "newer" comparisons (signed distance) unambiguous
// and leaves a full history window of slack before the wrap point.
inline constexpr u32 kSequenceNumberBits = 32;
inline constexpr u32 kSeqNumberHalf = 1u << (kSequenceNumberBits - 1u);
inline constexpr u32 kSendMarginSequenceLength = kAckHistoryBits;
// Largest margin accepted by set_send_margin(). kSeqNumberHalf - length - 2
// makes length + 1 + margin == kSeqNumberHalf - 1, the last safe value.
inline constexpr u32 kMaxSendMargin = kSeqNumberHalf - kSendMarginSequenceLength - 2u;
// Liveness probes sent while held back are coalesced to at most one per interval.
inline constexpr u64 kSendMarginProbeIntervalUs = 1'000'000;

// Wrap-safety predicate: false exactly when
// `sequence_length + 1 + margin >= SeqNumberHalf`. Widened to u64 so the sum
// cannot overflow before the comparison.
[[nodiscard]] constexpr bool can_send_with_margin(u32 sequence_length,
                                                  u32 margin) noexcept {
    return static_cast<u64>(sequence_length) + 1u + static_cast<u64>(margin) <
           static_cast<u64>(kSeqNumberHalf);
}

[[nodiscard]] constexpr u32 fnv1a32(const char* text, usize length) {
    u32 hash = 2166136261u;
    for (usize index = 0; index < length; ++index) {
        hash ^= static_cast<u8>(text[index]);
        hash *= 16777619u;
    }
    return hash;
}

} // namespace whale::net
