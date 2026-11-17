#include "whale/net/NetClient.h"

#include <utility>

namespace whale::net {

NetClient::NetClient(std::unique_ptr<INetTransport> transport, NetClientConfig config)
    : transport_(std::move(transport)), config_(config) {}

NetConnectionId NetClient::connection_id() const noexcept {
    return connection_ != nullptr ? connection_->id() : kInvalidConnection;
}

bool NetClient::connect(const TransportAddress& remote, u64 now_us) {
    if (transport_ == nullptr || state_ == HandshakeState::Active) {
        return false;
    }
    // A re-connect while a previous attempt is still outstanding must not leak
    // the old transport link: disconnect it (and drop its channel) before
    // dialing again, otherwise the abandoned connection stays open forever.
    if (transport_ != nullptr && connection_id_ != kInvalidConnection) {
        transport_->disconnect(connection_id_);
    }
    connection_.reset();
    connection_id_ = kInvalidConnection;

    connection_id_ = transport_->connect(remote);
    if (connection_id_ == kInvalidConnection) {
        state_ = HandshakeState::Closed;
        return false;
    }

    connection_ = std::make_unique<NetConnection>(*transport_, connection_id_, now_us);
    client_nonce_ = mix_u64(config_.nonce_seed ^ static_cast<u64>(connection_id_));
    connect_time_us_ = now_us;
    state_ = HandshakeState::Connecting;

    HelloMessage hello;
    hello.session_hash = config_.session_hash;
    hello.build_id = config_.build_id;
    hello.nonce = client_nonce_;
    (void)connection_->send_reliable(encode_hello(hello), now_us, "Hello");
    return true;
}

void NetClient::disconnect(u64 now_us) {
    (void)now_us;
    if (transport_ != nullptr && connection_id_ != kInvalidConnection) {
        transport_->disconnect(connection_id_);
    }
    state_ = HandshakeState::Closed;
}

void NetClient::poll(u64 now_us) {
    if (transport_ == nullptr) {
        return;
    }
    transport_->poll(now_us);
    if (connection_ != nullptr) {
        TransportEvent event;
        while (transport_->receive(event)) {
            if (event.connection != connection_id_) {
                continue;
            }
            connection_->handle_event(event, now_us);
            if (event.type == TransportEventType::Disconnected) {
                state_ = HandshakeState::Closed;
            }
        }
        connection_->poll(now_us);

        NetMessage message;
        while (connection_->receive(message)) {
            process_message(message, now_us);
        }
    }

    if (state_ != HandshakeState::Active && state_ != HandshakeState::Rejected &&
        state_ != HandshakeState::TimedOut && state_ != HandshakeState::Closed &&
        now_us >= connect_time_us_ + config_.handshake_timeout_us) {
        state_ = HandshakeState::TimedOut;
    }
}

void NetClient::process_message(const NetMessage& message, u64 now_us) {
    if (message.payload.empty()) {
        return;
    }
    // Once the session is live, every message is application data. Handshake
    // types are only meaningful before Active and must not be re-interpreted.
    if (state_ == HandshakeState::Active) {
        pending_.push_back(message);
        return;
    }
    const std::span<const u8> payload(message.payload.data(), message.payload.size());
    if (handshake_wire_guard_enabled()) {

        // message-type byte level). The type byte is read and allowlisted here,
        // before any handshake message struct is constructed or filled. Both a
        // BitReader failure and an unsupported type use the existing
        // ProtocolError rejection below; with the guard off this whole block is
        // skipped and the legacy type byte/silent default drop is unchanged.
        const HandshakeWireVerdict verdict =
            check_handshake_wire_type(payload, HandshakeWireRole::Client, state_);
        if (verdict.check != HandshakeWireCheck::Allowed) {
            rejection_ = handshake_wire_rejection(verdict.check);
            state_ = HandshakeState::Rejected;
            return;
        }
    }
    // Separate size-envelope gate, at the handshake
    // message boundary): runs AFTER the wire-type allowlist above and BEFORE any
    // decode_* struct is filled. Independent switch and counters; default OFF
    // passes through the legacy type/decode path unchanged.
    std::span<const u8> decode_payload = payload;
    u8 decoded_type = 0;
    if (handshake_size_guard_enabled()) {
        const HandshakeSizeVerdict size =
            check_handshake_size_envelope(payload, HandshakeWireRole::Client, state_);
        if (size.check != HandshakeSizeCheck::Allowed) {
            // BitstreamError clears the decoded type; InvalidValue classifies a
            // reader already past the declared end. Zero is not a handshake type,
            // so the switch default drops it: no handler and no queue regardless
            // of how the caller treats the error.
            decoded_type = 0;
        } else {
            decode_payload = size.body;
            decoded_type = decode_payload[0];
            note_size_handler_invocation();
        }
    } else {
        decoded_type = message.payload[0];
    }
    const auto type = static_cast<NetMessageType>(decoded_type);

    switch (type) {
        case NetMessageType::Challenge: {
            // Mirror the server's state machine: a Challenge is only meaningful
            // for a client that is still waiting for one. Accepting it in any
            // pre-Active state (or a Welcome before any Challenge) let a stale
            // or injected message skip the nonce exchange entirely.
            if (state_ != HandshakeState::Connecting) {
                rejection_ = HandshakeRejectReason::ProtocolError;
                state_ = HandshakeState::Rejected;
                return;
            }
            ChallengeMessage challenge;
            if (!decode_challenge(decode_payload, challenge)) {
                rejection_ = HandshakeRejectReason::ProtocolError;
                state_ = HandshakeState::Rejected;
                return;
            }
            server_nonce_ = challenge.nonce;
            AuthMessage auth;
            auth.token = make_auth_token(client_nonce_, server_nonce_);
            if (connection_ != nullptr) {
                (void)connection_->send_reliable(encode_auth(auth), now_us, "Auth");
            }
            state_ = HandshakeState::Authenticating;
            return;
        }
        case NetMessageType::Welcome: {
            if (state_ != HandshakeState::Authenticating) {
                rejection_ = HandshakeRejectReason::ProtocolError;
                state_ = HandshakeState::Rejected;
                return;
            }
            WelcomeMessage welcome;
            if (!decode_welcome(decode_payload, welcome)) {
                rejection_ = HandshakeRejectReason::ProtocolError;
                state_ = HandshakeState::Rejected;
                return;
            }
            player_id_ = welcome.player_id;
            ReadyMessage ready;
            ready.content_hash = config_.content_hash;
            if (connection_ != nullptr) {
                (void)connection_->send_reliable(encode_ready(ready), now_us, "Ready");
            }
            state_ = HandshakeState::Active;
            return;
        }
        case NetMessageType::Reject: {
            RejectMessage reject;
            if (!decode_reject(decode_payload, reject)) {
                rejection_ = HandshakeRejectReason::ProtocolError;
                state_ = HandshakeState::Rejected;
                return;
            }
            rejection_ = reject.reason;
            rejection_hash_ = reject.session_hash_low32;
            state_ = HandshakeState::Rejected;
            if (transport_ != nullptr && connection_id_ != kInvalidConnection) {
                transport_->disconnect(connection_id_);
            }
            return;
        }
        default:
            // Before Active the client only understands handshake messages.
            // Application data from a server that has not completed the
            // handshake (or a stray pre-Active payload) is dropped, not
            // queued: the reliable channel guarantees the Welcome arrives
            // before any application message the server sends afterwards.
            return;
    }
}

bool NetClient::send_reliable(std::span<const u8> payload, u64 now_us) {
    return connection_ != nullptr && connection_->send_reliable(payload, now_us);
}

bool send_reliable(NetClient& client,
                   std::span<const u8> payload,
                   u64 now_us,
                   std::string_view label) {
    NetConnection* channel = client.connection();
    return channel != nullptr && channel->send_reliable(payload, now_us, label);
}

bool NetClient::send_unreliable(std::span<const u8> payload, u64 now_us) {
    return connection_ != nullptr && connection_->send_unreliable(payload, now_us);
}

bool NetClient::receive(NetMessage& message) {
    if (pending_.empty()) {
        return false;
    }
    message = std::move(pending_.front());
    pending_.pop_front();
    return true;
}

} // namespace whale::net
