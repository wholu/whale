#include "whale/net/NetHandshake.h"

#include "whale/core/Log.h"
#include "whale/net/NetBitStream.h"

#include <atomic>

namespace whale::net {

namespace {

constexpr u64 kAuthSecret = 0x9E3779B97F4A7C15ull;

// Process-wide opt-in guard state. With the flag off, the client/server read
// sites keep their original type-byte read and silent default drop; none of
// these counters is consulted on that path.
std::atomic<bool> g_wire_guard_enabled{false};
std::atomic<u64> g_wire_rejections{0};
std::atomic<u32> g_wire_warning_episodes{0};
std::atomic<bool> g_wire_warning_latched{false};
std::atomic<u64> g_decoder_invocations{0};


// handshake message boundary). Defaults mirror the wire guard: off, all counters
// zero, no warning latched. None of this is consulted on the legacy path.
std::atomic<bool> g_size_guard_enabled{false};
std::atomic<u64> g_size_invalid_rejections{0};
std::atomic<u64> g_size_bitstream_errors{0};
std::atomic<u64> g_size_handler_invocations{0};
std::atomic<u64> g_size_queued{0};
std::atomic<u64> g_size_seek_backwards{0};
std::atomic<u32> g_size_warning_episodes{0};
std::atomic<bool> g_size_warning_latched{false};


// bytes here because Whale's BitReader is byte-oriented; total_size includes
// these three header bytes.
constexpr usize kSizeEnvelopeHeaderBytes = 3u;

void record_size_refusal(HandshakeWireRole role, HandshakeState phase, const char* detail) {
    bool expected = false;
    if (g_size_warning_latched.compare_exchange_strong(expected, true,
                                                       std::memory_order_relaxed)) {
        g_size_warning_episodes.fetch_add(1u, std::memory_order_relaxed);
        WHALE_LOG_WARN("net.handshake.size",
                       "size envelope refused: role={} phase={} detail={}; dropping before "
                       "decode (forward-only seek, no handler)",
                       role == HandshakeWireRole::Client ? "client" : "server",
                       static_cast<unsigned>(phase), detail);
    }
}

void record_size_invalid(HandshakeWireRole role, HandshakeState phase, const char* detail) {
    g_size_invalid_rejections.fetch_add(1u, std::memory_order_relaxed);
    record_size_refusal(role, phase, detail);
}

void record_size_bitstream_error(HandshakeWireRole role, HandshakeState phase) {
    g_size_bitstream_errors.fetch_add(1u, std::memory_order_relaxed);
    record_size_refusal(role, phase, "short-header-read");
}

// Opt-in framing: wrap the legacy payload (which already starts with its type
// byte) in a header that repeats the type byte at offset 0 so the existing wire
// allowlist keeps reading payload[0], plus the declared total size. With the
// gate off this returns the original bytes unchanged.
std::vector<u8> finish_handshake_payload(BitWriter& writer) {
    std::vector<u8> inner = writer.take();
    if (!handshake_size_guard_enabled() || inner.empty()) {
        return inner;
    }
    const auto total = static_cast<u16>(kSizeEnvelopeHeaderBytes + inner.size());
    BitWriter envelope;
    envelope.write_u8(inner.front());
    envelope.write_u16(total);
    envelope.write_bytes(inner);
    return envelope.take();
}

void record_wire_refusal(HandshakeWireRole role,
                         HandshakeState phase,
                         HandshakeWireCheck check) {
    g_wire_rejections.fetch_add(1u, std::memory_order_relaxed);
    bool expected = false;
    if (g_wire_warning_latched.compare_exchange_strong(expected, true,
                                                       std::memory_order_relaxed)) {
        g_wire_warning_episodes.fetch_add(1u, std::memory_order_relaxed);
        WHALE_LOG_WARN("net.handshake.wire",
                       "wire type refused: role={} phase={} check={}; rejecting with "
                       "ProtocolError before decoding a message struct",
                       role == HandshakeWireRole::Client ? "client" : "server",
                       static_cast<unsigned>(phase),
                       check == HandshakeWireCheck::ReadError ? "read-error" : "unsupported-type");
    }
}

bool begin_message(std::span<const u8> payload, NetMessageType expected, BitReader& reader) {
    reader = BitReader(payload);
    u8 type = 0;
    if (!reader.read_u8(type) || type != static_cast<u8>(expected)) {
        return false;
    }
    return true;
}

} // namespace

u64 mix_u64(u64 value) {
    value += 0x9E3779B97F4A7C15ull;
    value = (value ^ (value >> 30u)) * 0xBF58476D1CE4E5B9ull;
    value = (value ^ (value >> 27u)) * 0x94D049BB133111EBull;
    return value ^ (value >> 31u);
}

u64 make_auth_token(u64 client_nonce, u64 server_nonce) {
    return mix_u64(client_nonce ^ mix_u64(server_nonce ^ kAuthSecret));
}

bool is_supported_handshake_type(u8 type_byte,
                                 HandshakeWireRole role,
                                 HandshakeState phase) noexcept {
    const auto is = [type_byte](NetMessageType expected) {
        return type_byte == static_cast<u8>(expected);
    };
    // The one message either peer may send at any point before Active.
    if (phase != HandshakeState::Active && is(NetMessageType::Reject)) {
        return true;
    }
    switch (role) {
        case HandshakeWireRole::Client:
            switch (phase) {
                case HandshakeState::Connecting:
                    return is(NetMessageType::Challenge);
                case HandshakeState::Authenticating:
                    return is(NetMessageType::Welcome);
                default:
                    return false;
            }
        case HandshakeWireRole::Server:
            switch (phase) {
                case HandshakeState::Connecting:
                    return is(NetMessageType::Hello);
                case HandshakeState::Challenging:
                    return is(NetMessageType::Auth);
                case HandshakeState::Loading:
                    return is(NetMessageType::Ready);
                default:
                    return false;
            }
    }
    return false;
}

HandshakeWireVerdict check_handshake_wire_type(std::span<const u8> payload,
                                               HandshakeWireRole role,
                                               HandshakeState phase) {
    HandshakeWireVerdict verdict;
    BitReader reader(payload);
    if (!reader.read_u8(verdict.type_byte) || !reader.ok()) {
        verdict.check = HandshakeWireCheck::ReadError;
    } else if (!is_supported_handshake_type(verdict.type_byte, role, phase)) {
        verdict.check = HandshakeWireCheck::UnsupportedType;
    }
    if (verdict.check != HandshakeWireCheck::Allowed) {
        record_wire_refusal(role, phase, verdict.check);
    }
    return verdict;
}

HandshakeRejectReason handshake_wire_rejection(HandshakeWireCheck check) noexcept {
    (void)check;
    return HandshakeRejectReason::ProtocolError;
}

void set_handshake_wire_guard_enabled(bool enabled) noexcept {
    g_wire_guard_enabled.store(enabled, std::memory_order_relaxed);
}

bool handshake_wire_guard_enabled() noexcept {
    return g_wire_guard_enabled.load(std::memory_order_relaxed);
}

void reset_handshake_wire_guard() noexcept {
    g_wire_rejections.store(0u, std::memory_order_relaxed);
    g_wire_warning_episodes.store(0u, std::memory_order_relaxed);
    g_wire_warning_latched.store(false, std::memory_order_relaxed);
    g_decoder_invocations.store(0u, std::memory_order_relaxed);
}

u64 handshake_wire_rejections() noexcept {
    return g_wire_rejections.load(std::memory_order_relaxed);
}

u32 handshake_wire_warning_episodes() noexcept {
    return g_wire_warning_episodes.load(std::memory_order_relaxed);
}

u64 handshake_decoder_invocations() noexcept {
    return g_decoder_invocations.load(std::memory_order_relaxed);
}

void set_handshake_size_guard_enabled(bool enabled) noexcept {
    g_size_guard_enabled.store(enabled, std::memory_order_relaxed);
}

bool handshake_size_guard_enabled() noexcept {
    return g_size_guard_enabled.load(std::memory_order_relaxed);
}

void reset_handshake_size_guard() noexcept {
    g_size_invalid_rejections.store(0u, std::memory_order_relaxed);
    g_size_bitstream_errors.store(0u, std::memory_order_relaxed);
    g_size_handler_invocations.store(0u, std::memory_order_relaxed);
    g_size_queued.store(0u, std::memory_order_relaxed);
    g_size_seek_backwards.store(0u, std::memory_order_relaxed);
    g_size_warning_episodes.store(0u, std::memory_order_relaxed);
    g_size_warning_latched.store(false, std::memory_order_relaxed);
}

void clear_handshake_size_warning_latch() noexcept {
    g_size_warning_latched.store(false, std::memory_order_relaxed);
}

u64 handshake_size_invalid_rejections() noexcept {
    return g_size_invalid_rejections.load(std::memory_order_relaxed);
}

u64 handshake_size_bitstream_errors() noexcept {
    return g_size_bitstream_errors.load(std::memory_order_relaxed);
}

u64 handshake_size_handler_invocations() noexcept {
    return g_size_handler_invocations.load(std::memory_order_relaxed);
}

u64 handshake_size_queued() noexcept {
    return g_size_queued.load(std::memory_order_relaxed);
}

u64 handshake_size_seek_backwards() noexcept {
    return g_size_seek_backwards.load(std::memory_order_relaxed);
}

u32 handshake_size_warning_episodes() noexcept {
    return g_size_warning_episodes.load(std::memory_order_relaxed);
}

// (Iris validates the size read in the FNetRPC header),
// Whale
// has no RPC/function resolution and the only live callers in this tree are the
// loopback handshake harness/tests, not a shipped gameplay caller.
HandshakeSizeVerdict check_handshake_size_envelope(std::span<const u8> payload,
                                                   HandshakeWireRole role,
                                                   HandshakeState phase) {
    HandshakeSizeVerdict verdict;
    BitReader reader(payload);
    u8 type = 0;
    if (!reader.read_u8(type) || !reader.read_u16(verdict.total_size) || !reader.ok()) {
        // Short header read: the bitstream-error path clears the decoded type so
        // no handler can run regardless of how the caller treats the error.
        verdict.check = HandshakeSizeCheck::BitstreamError;
        verdict.type_byte = 0;
        record_size_bitstream_error(role, phase);
        return verdict;
    }
    verdict.type_byte = type;
    verdict.declared_end = static_cast<usize>(verdict.total_size);

    if (verdict.total_size <= kSizeEnvelopeHeaderBytes) {
        // The reader has already passed the declared end; a seek there would be
        // backwards. Classify as invalid_value and never seek.
        verdict.check = HandshakeSizeCheck::InvalidValue;
        verdict.reader_past_declared_end = reader.offset() > verdict.declared_end;
        verdict.type_byte = 0;
        record_size_invalid(role, phase, "declared-size-not-larger-than-header");
        return verdict;
    }
    if (payload.size() < verdict.declared_end) {
        // remaining (after the header) < total_size - header: overlong declaration.
        verdict.check = HandshakeSizeCheck::InvalidValue;
        verdict.type_byte = 0;
        record_size_invalid(role, phase, "declared-size-exceeds-available-bytes");
        return verdict;
    }
    if (payload.size() <= kSizeEnvelopeHeaderBytes ||
        payload[kSizeEnvelopeHeaderBytes] != type ||
        !is_supported_handshake_type(type, role, phase)) {
        // Resolution/unsupported-type analogue: the enclosed message type must
        // match the envelope and be legal for this role/phase.
        verdict.check = HandshakeSizeCheck::InvalidValue;
        verdict.reader_past_declared_end = reader.offset() > verdict.declared_end;
        verdict.type_byte = 0;
        record_size_invalid(role, phase, "unsupported-or-mismatched-type");
        return verdict;
    }
    // Bounded FORWARD seek only: header end -> declared end, already proven to
    // lie within the payload. A backwards target is refused, never performed.
    if (verdict.declared_end < reader.offset()) {
        g_size_seek_backwards.fetch_add(1u, std::memory_order_relaxed);
        verdict.check = HandshakeSizeCheck::InvalidValue;
        verdict.type_byte = 0;
        record_size_invalid(role, phase, "seek-backwards-refused");
        return verdict;
    }
    verdict.body = payload.subspan(kSizeEnvelopeHeaderBytes,
                                   verdict.declared_end - kSizeEnvelopeHeaderBytes);
    verdict.check = HandshakeSizeCheck::Allowed;
    // "queued": the message was admitted past the boundary for handling. Refusal
    // paths above return without incrementing it and without running a handler.
    g_size_queued.fetch_add(1u, std::memory_order_relaxed);
    return verdict;
}

HandshakeRejectReason handshake_size_rejection(HandshakeSizeCheck check) noexcept {
    (void)check;
    return HandshakeRejectReason::ProtocolError;
}

void note_size_handler_invocation() noexcept {
    if (handshake_size_guard_enabled()) {
        g_size_handler_invocations.fetch_add(1u, std::memory_order_relaxed);
    }
}

std::vector<u8> encode_hello(const HelloMessage& message) {
    BitWriter writer;
    writer.write_u8(static_cast<u8>(NetMessageType::Hello));
    writer.write_u32(message.session_hash);
    writer.write_u32(message.build_id);
    writer.write_u64(message.nonce);
    return finish_handshake_payload(writer);
}

std::vector<u8> encode_challenge(const ChallengeMessage& message) {
    BitWriter writer;
    writer.write_u8(static_cast<u8>(NetMessageType::Challenge));
    writer.write_u64(message.nonce);
    writer.write_u64(message.server_tick);
    return finish_handshake_payload(writer);
}

std::vector<u8> encode_auth(const AuthMessage& message) {
    BitWriter writer;
    writer.write_u8(static_cast<u8>(NetMessageType::Auth));
    writer.write_u64(message.token);
    return finish_handshake_payload(writer);
}

std::vector<u8> encode_welcome(const WelcomeMessage& message) {
    BitWriter writer;
    writer.write_u8(static_cast<u8>(NetMessageType::Welcome));
    writer.write_u32(message.player_id);
    writer.write_u64(message.server_tick);
    return finish_handshake_payload(writer);
}

std::vector<u8> encode_ready(const ReadyMessage& message) {
    BitWriter writer;
    writer.write_u8(static_cast<u8>(NetMessageType::Ready));
    writer.write_u32(message.content_hash);
    return finish_handshake_payload(writer);
}

std::vector<u8> encode_reject(const RejectMessage& message) {
    BitWriter writer;
    writer.write_u8(static_cast<u8>(NetMessageType::Reject));
    writer.write_u8(static_cast<u8>(message.reason));
    writer.write_u32(message.session_hash_low32);
    return finish_handshake_payload(writer);
}

bool decode_hello(std::span<const u8> payload, HelloMessage& message) {
    ++g_decoder_invocations;
    BitReader reader(payload);
    if (!begin_message(payload, NetMessageType::Hello, reader)) {
        return false;
    }
    return reader.read_u32(message.session_hash) && reader.read_u32(message.build_id) &&
           reader.read_u64(message.nonce) && reader.ok() && reader.at_end();
}

bool decode_challenge(std::span<const u8> payload, ChallengeMessage& message) {
    ++g_decoder_invocations;
    BitReader reader(payload);
    if (!begin_message(payload, NetMessageType::Challenge, reader)) {
        return false;
    }
    return reader.read_u64(message.nonce) && reader.read_u64(message.server_tick) &&
           reader.ok() && reader.at_end();
}

bool decode_auth(std::span<const u8> payload, AuthMessage& message) {
    ++g_decoder_invocations;
    BitReader reader(payload);
    if (!begin_message(payload, NetMessageType::Auth, reader)) {
        return false;
    }
    return reader.read_u64(message.token) && reader.ok() && reader.at_end();
}

bool decode_welcome(std::span<const u8> payload, WelcomeMessage& message) {
    ++g_decoder_invocations;
    BitReader reader(payload);
    if (!begin_message(payload, NetMessageType::Welcome, reader)) {
        return false;
    }
    return reader.read_u32(message.player_id) && reader.read_u64(message.server_tick) &&
           reader.ok() && reader.at_end();
}

bool decode_ready(std::span<const u8> payload, ReadyMessage& message) {
    ++g_decoder_invocations;
    BitReader reader(payload);
    if (!begin_message(payload, NetMessageType::Ready, reader)) {
        return false;
    }
    return reader.read_u32(message.content_hash) && reader.ok() && reader.at_end();
}

bool decode_reject(std::span<const u8> payload, RejectMessage& message) {
    ++g_decoder_invocations;
    BitReader reader(payload);
    if (!begin_message(payload, NetMessageType::Reject, reader)) {
        return false;
    }
    u8 reason = 0;
    if (!reader.read_u8(reason) || !reader.read_u32(message.session_hash_low32)) {
        return false;
    }
    message.reason = static_cast<HandshakeRejectReason>(reason);
    return reader.ok() && reader.at_end();
}

} // namespace whale::net
