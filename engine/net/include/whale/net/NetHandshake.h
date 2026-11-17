#pragma once

#include "whale/core/Config.h"
#include "whale/net/NetConfig.h"
#include "whale/net/NetTypes.h"

#include <span>
#include <vector>

namespace whale::net {

enum class HandshakeState : u8 {
    Idle = 0,
    Connecting,
    Challenging,
    Authenticating,
    Loading,
    Active,
    Rejected,
    TimedOut,
    Closed,
};

enum class HandshakeRejectReason : u8 {
    None = 0,
    VersionMismatch,
    ServerFull,
    BadToken,
    Timeout,
    ProtocolError,
};


// allocating the decoded message struct) was, in Whale
// style; no the reference code or data is copied. Whale has no CBOR/JSON/TaggedProperty
// multi-format serializer and no protocol-11 negotiation, so this scoped port
// works at the message-type byte level only. "Before allocation" here means
// before constructing or filling the stack message struct in the client/server
// message handlers, not before a heap allocation.
//
// Opt-in and default off. The flag and diagnostics live here rather than in
// NetClientConfig/NetServerConfig because this port may only touch the
// handshake module and the two handler .cpp files.
enum class HandshakeWireRole : u8 {
    Client = 0,
    Server = 1,
};

enum class HandshakeWireCheck : u8 {
    Allowed = 0,
    UnsupportedType,
    ReadError,
};

struct HandshakeWireVerdict {
    HandshakeWireCheck check = HandshakeWireCheck::Allowed;
    u8 type_byte = 0;
};

// Allowlist of the handshake type bytes a peer may send in a given pre-Active
// phase. Reject is legal in every non-Active phase for both roles; everything
// else is role- and phase-specific. Active allows nothing (those bytes are then
// ordinary application data and never reach this helper).
[[nodiscard]] bool is_supported_handshake_type(u8 type_byte,
                                              HandshakeWireRole role,
                                              HandshakeState phase) noexcept;

// Shared type-byte gate used at the read site in both message handlers. A
// refusal increments the rejection counter and emits at most one warning per
// episode (the latch is cleared by reset_handshake_wire_guard()).
[[nodiscard]] HandshakeWireVerdict check_handshake_wire_type(std::span<const u8> payload,
                                                             HandshakeWireRole role,
                                                             HandshakeState phase);

// Both refusal kinds map to the existing ProtocolError rejection path.
[[nodiscard]] HandshakeRejectReason handshake_wire_rejection(HandshakeWireCheck check) noexcept;

void set_handshake_wire_guard_enabled(bool enabled) noexcept;
[[nodiscard]] bool handshake_wire_guard_enabled() noexcept;
// Clears the counters and the one-shot warning latch; keeps the opt-in flag.
void reset_handshake_wire_guard() noexcept;
[[nodiscard]] u64 handshake_wire_rejections() noexcept;
[[nodiscard]] u32 handshake_wire_warning_episodes() noexcept;
// Diagnostic count of decode_* calls, so a test can prove a refusal happened
// before any message struct was decoded.
[[nodiscard]] u64 handshake_decoder_invocations() noexcept;



// data is copied. Whale has no Iris RPC/function resolution and no FNetRPC
// header, so the declared-size envelope is checked at the HANDSHAKE MESSAGE
// boundary instead of at an RPC function header. There is no execution latch
// beyond clearing the decoded type: zero is not a handshake type, so dispatch
// falls through to the existing drop default and no handler runs.
// Honest scope: the only live callers of this path in this tree are the loopback
// handshake harness/tests, not a shipped gameplay caller. The guard is opt-in
// and default OFF; with it off the encode/decode path is byte-identical.
//
// Whale's BitReader is byte-oriented despite its name, so "header bits" below
// is measured in bytes: the envelope header is one type byte plus a little-
// endian u16 total_size, i.e. 3 header bytes. total_size INCLUDES those 3 bytes.
// The legacy message payload (which repeats the type byte at its start) is the
// envelope body, so decode_* stays byte-identical when handed the body span.
enum class HandshakeSizeCheck : u8 {
    Allowed = 0,
    InvalidValue,   // declared size <= header, > remaining, or resolution mismatch
    BitstreamError, // short type/size read; decoded type is cleared
};

struct HandshakeSizeVerdict {
    HandshakeSizeCheck check = HandshakeSizeCheck::Allowed;
    u8 type_byte = 0; // zeroed on any refusal so no handler can run
    u16 total_size = 0;
    usize declared_end = 0;
    bool reader_past_declared_end = false;
    std::span<const u8> body{}; // only meaningful when check == Allowed
};

// Separate opt-in switch and counters, independent of the wire-type guard.
void set_handshake_size_guard_enabled(bool enabled) noexcept;
[[nodiscard]] bool handshake_size_guard_enabled() noexcept;
void reset_handshake_size_guard() noexcept;
// Starts a new warning episode without zeroing the rejection counters.
void clear_handshake_size_warning_latch() noexcept;
[[nodiscard]] u64 handshake_size_invalid_rejections() noexcept;
[[nodiscard]] u64 handshake_size_bitstream_errors() noexcept;
[[nodiscard]] u64 handshake_size_handler_invocations() noexcept;
[[nodiscard]] u64 handshake_size_queued() noexcept;
[[nodiscard]] u64 handshake_size_seek_backwards() noexcept;
[[nodiscard]] u32 handshake_size_warning_episodes() noexcept;
// Ran after the wire-type allowlist and before any decode_* struct is filled.
[[nodiscard]] HandshakeSizeVerdict check_handshake_size_envelope(std::span<const u8> payload,
                                                                HandshakeWireRole role,
                                                                HandshakeState phase);
[[nodiscard]] HandshakeRejectReason handshake_size_rejection(HandshakeSizeCheck check) noexcept;
// Increments the handler-invocation diagnostic (only while the gate is on); the
// handler calls it immediately before dispatching so a gated refusal cannot run
// a handler and still be counted.
void note_size_handler_invocation() noexcept;

struct HelloMessage {
    u32 session_hash = 0;
    u32 build_id = 0;
    u64 nonce = 0;
};

struct ChallengeMessage {
    u64 nonce = 0;
    u64 server_tick = 0;
};

struct AuthMessage {
    u64 token = 0;
};

struct WelcomeMessage {
    u32 player_id = 0;
    u64 server_tick = 0;
};

struct ReadyMessage {
    u32 content_hash = 0;
};

struct RejectMessage {
    HandshakeRejectReason reason = HandshakeRejectReason::None;
    u32 session_hash_low32 = 0;
};

[[nodiscard]] u64 make_auth_token(u64 client_nonce, u64 server_nonce);
[[nodiscard]] u64 mix_u64(u64 value);

[[nodiscard]] std::vector<u8> encode_hello(const HelloMessage& message);
[[nodiscard]] std::vector<u8> encode_challenge(const ChallengeMessage& message);
[[nodiscard]] std::vector<u8> encode_auth(const AuthMessage& message);
[[nodiscard]] std::vector<u8> encode_welcome(const WelcomeMessage& message);
[[nodiscard]] std::vector<u8> encode_ready(const ReadyMessage& message);
[[nodiscard]] std::vector<u8> encode_reject(const RejectMessage& message);

[[nodiscard]] bool decode_hello(std::span<const u8> payload, HelloMessage& message);
[[nodiscard]] bool decode_challenge(std::span<const u8> payload, ChallengeMessage& message);
[[nodiscard]] bool decode_auth(std::span<const u8> payload, AuthMessage& message);
[[nodiscard]] bool decode_welcome(std::span<const u8> payload, WelcomeMessage& message);
[[nodiscard]] bool decode_ready(std::span<const u8> payload, ReadyMessage& message);
[[nodiscard]] bool decode_reject(std::span<const u8> payload, RejectMessage& message);

} // namespace whale::net
