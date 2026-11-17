#include "whale/net/NetServer.h"

#include <iterator>
#include <utility>

namespace whale::net {

NetServer::NetServer(std::unique_ptr<INetTransport> transport, NetServerConfig config)
    : transport_(std::move(transport)), config_(config) {}

bool NetServer::start() {
    if (transport_ == nullptr) {
        return false;
    }
    started_ = transport_->listen(config_.port);
    return started_;
}

void NetServer::stop(u64 now_us) {
    (void)now_us;
    peers_.clear();
    started_ = false;
}

void NetServer::poll(u64 now_us) {
    if (transport_ == nullptr || !started_) {
        return;
    }
    transport_->poll(now_us);

    TransportEvent event;
    while (transport_->receive(event)) {
        handle_event(event, now_us);
    }

    // Iterator loop: timed-out and idle peers are erased from peers_ so their
    // client slots return to the pool immediately. Parking a TimedOut peer in
    // the map made peers_.size() over-report and permanently wedged
    // max_clients for silent clients.
    for (auto iterator = peers_.begin(); iterator != peers_.end();) {
        Peer& peer = iterator->second;
        if (peer.channel != nullptr) {
            peer.channel->poll(now_us);
            NetMessage message;
            while (peer.channel->receive(message)) {
                process_message(peer, message, now_us);
            }
        }
        bool erase_peer = false;
        if (peer.state != HandshakeState::Active &&
            peer.state != HandshakeState::Rejected &&
            peer.state != HandshakeState::Closed &&
            now_us >= peer.connected_at_us + config_.handshake_timeout_us) {
            send_reject(peer, HandshakeRejectReason::Timeout, now_us);
            peer.state = HandshakeState::TimedOut;
            erase_peer = true;
        } else if (peer.state == HandshakeState::Active && config_.idle_timeout_us != 0u &&
                   now_us >= peer.last_activity_us + config_.idle_timeout_us) {
            // A silent Active peer: crash, power loss, or a dead path the
            // transport could not detect. Free the slot; the client will
            // re-handshake when it comes back.
            erase_peer = true;
        }
        iterator = erase_peer ? peers_.erase(iterator) : std::next(iterator);
    }
}

void NetServer::handle_event(const TransportEvent& event, u64 now_us) {
    switch (event.type) {
        case TransportEventType::Connected: {
            // Rejected/TimedOut/Closed peers stay listed in peers() for the
            // application to inspect, but they no longer occupy client slots:
            // a stale rejection must not wedge the server at max_clients.
            usize occupied = 0;
            for (const auto& [connection, peer] : peers_) {
                (void)connection;
                if (peer.state != HandshakeState::Rejected &&
                    peer.state != HandshakeState::TimedOut &&
                    peer.state != HandshakeState::Closed) {
                    ++occupied;
                }
            }
            if (occupied >= config_.max_clients) {
                auto rejection = std::make_unique<NetConnection>(*transport_, event.connection, now_us);
                RejectMessage message;
                message.reason = HandshakeRejectReason::ServerFull;
                message.session_hash_low32 = config_.session_hash;
                (void)rejection->send_reliable(encode_reject(message), now_us,
                                               "ServerFullReject");
                return;
            }
            Peer peer;
            peer.connection = event.connection;
            peer.channel = std::make_unique<NetConnection>(*transport_, event.connection, now_us);
            peer.state = HandshakeState::Connecting;
            peer.connected_at_us = now_us;
            peer.last_activity_us = now_us;
            peers_.emplace(event.connection, std::move(peer));
            return;
        }
        case TransportEventType::Disconnected: {
            peers_.erase(event.connection);
            return;
        }
        case TransportEventType::Message: {
            const auto entry = peers_.find(event.connection);
            if (entry == peers_.end() || entry->second.channel == nullptr) {
                return;
            }
            entry->second.last_activity_us = now_us;
            entry->second.channel->handle_event(event, now_us);
            return;
        }
    }
}

void NetServer::process_message(Peer& peer, const NetMessage& message, u64 now_us) {
    if (message.payload.empty()) {
        return;
    }
    // Active peers only exchange application data. A payload that happens to
    // start with a handshake type byte must not tear down a live session.
    if (peer.state == HandshakeState::Active) {
        // The same budget as the connection delivery queue: a stalled server
        // consumer must not turn one peer's pending list into unbounded memory.
        // Drop-oldest keeps the freshest application state, matching
        // NetConnection::deliver_received.
        if (peer.pending.size() >= kReceivedBacklogLimit) {
            peer.pending.pop_front();
        }
        peer.pending.push_back(message);
        return;
    }
    if (peer.state == HandshakeState::Rejected || peer.state == HandshakeState::TimedOut ||
        peer.state == HandshakeState::Closed) {
        return;
    }
    const std::span<const u8> payload(message.payload.data(), message.payload.size());
    if (handshake_wire_guard_enabled()) {

        // message-type byte level). Refuse an unsupported type before any
        // decoded message struct is built; the existing send_reject ProtocolError
        // path is shared with a BitReader failure. With the guard off the legacy
        // type byte read and silent default drop are unchanged.
        const HandshakeWireVerdict verdict =
            check_handshake_wire_type(payload, HandshakeWireRole::Server, peer.state);
        if (verdict.check != HandshakeWireCheck::Allowed) {
            send_reject(peer, handshake_wire_rejection(verdict.check), now_us);
            peer.state = HandshakeState::Rejected;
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
            check_handshake_size_envelope(payload, HandshakeWireRole::Server, peer.state);
        if (size.check != HandshakeSizeCheck::Allowed) {
            // BitstreamError clears the decoded type; InvalidValue classifies a
            // reader already past the declared end. Zero is not a handshake type,
            // so the switch default drops it: no handler and no queue regardless
            // of how the caller treats the error; the peer keeps its state.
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
        case NetMessageType::Hello: {
            if (peer.state != HandshakeState::Connecting &&
                peer.state != HandshakeState::Challenging) {
                send_reject(peer, HandshakeRejectReason::ProtocolError, now_us);
                peer.state = HandshakeState::Rejected;
                return;
            }
            HelloMessage hello;
            if (!decode_hello(decode_payload, hello)) {
                send_reject(peer, HandshakeRejectReason::ProtocolError, now_us);
                peer.state = HandshakeState::Rejected;
                return;
            }
            if (hello.session_hash != config_.session_hash) {
                send_reject(peer, HandshakeRejectReason::VersionMismatch, now_us);
                peer.state = HandshakeState::Rejected;
                return;
            }
            peer.client_nonce = hello.nonce;
            peer.server_nonce = mix_u64(config_.nonce_seed ^
                                        (static_cast<u64>(peer.connection) << 16u) ^
                                        peer.connected_at_us);
            ChallengeMessage challenge;
            challenge.nonce = peer.server_nonce;
            challenge.server_tick = now_us / 16'666u;
            if (peer.channel != nullptr) {
                (void)peer.channel->send_reliable(encode_challenge(challenge), now_us,
                                                  "Challenge");
            }
            peer.state = HandshakeState::Challenging;
            return;
        }
        case NetMessageType::Auth: {
            if (peer.state != HandshakeState::Challenging) {
                send_reject(peer, HandshakeRejectReason::ProtocolError, now_us);
                peer.state = HandshakeState::Rejected;
                return;
            }
            AuthMessage auth;
            if (!decode_auth(decode_payload, auth)) {
                send_reject(peer, HandshakeRejectReason::ProtocolError, now_us);
                peer.state = HandshakeState::Rejected;
                return;
            }
            if (auth.token != make_auth_token(peer.client_nonce, peer.server_nonce)) {
                send_reject(peer, HandshakeRejectReason::BadToken, now_us);
                peer.state = HandshakeState::Rejected;
                return;
            }
            if (peer.player_id == 0u) {
                peer.player_id = next_player_id_++;
            }
            WelcomeMessage welcome;
            welcome.player_id = peer.player_id;
            welcome.server_tick = now_us / 16'666u;
            if (peer.channel != nullptr) {
                (void)peer.channel->send_reliable(encode_welcome(welcome), now_us, "Welcome");
            }
            peer.state = HandshakeState::Loading;
            return;
        }
        case NetMessageType::Ready: {
            if (peer.state != HandshakeState::Loading) {
                send_reject(peer, HandshakeRejectReason::ProtocolError, now_us);
                peer.state = HandshakeState::Rejected;
                return;
            }
            ReadyMessage ready;
            if (!decode_ready(decode_payload, ready)) {
                send_reject(peer, HandshakeRejectReason::ProtocolError, now_us);
                peer.state = HandshakeState::Rejected;
                return;
            }
            peer.state = HandshakeState::Active;
            return;
        }
        default:
            // Pre-handshake application data is dropped, never queued. The
            // peer is not authenticated yet, so a payload that does not parse
            // as a handshake message has no business reaching the game; queueing
            // it let a client inject application data before the Welcome.
            return;
    }
}

void NetServer::send_reject(Peer& peer, HandshakeRejectReason reason, u64 now_us) {
    peer.rejection = reason;
    if (peer.channel == nullptr) {
        return;
    }
    RejectMessage message;
    message.reason = reason;
    message.session_hash_low32 = config_.session_hash;
    (void)peer.channel->send_reliable(encode_reject(message), now_us, "Reject");
}

NetServerPeer NetServer::peer(NetConnectionId connection) const {
    const auto entry = peers_.find(connection);
    if (entry == peers_.end()) {
        return {};
    }
    NetServerPeer view;
    view.connection = entry->second.connection;
    view.state = entry->second.state;
    view.player_id = entry->second.player_id;
    view.connected_at_us = entry->second.connected_at_us;
    view.rejection = entry->second.rejection;
    return view;
}

std::vector<NetServerPeer> NetServer::peers() const {
    std::vector<NetServerPeer> result;
    result.reserve(peers_.size());
    for (const auto& [connection, peer] : peers_) {
        (void)connection;
        NetServerPeer view;
        view.connection = peer.connection;
        view.state = peer.state;
        view.player_id = peer.player_id;
        view.connected_at_us = peer.connected_at_us;
        view.rejection = peer.rejection;
        result.push_back(view);
    }
    return result;
}

std::vector<NetConnectionId> NetServer::active_peers() const {
    std::vector<NetConnectionId> result;
    for (const auto& [connection, peer] : peers_) {
        if (peer.state == HandshakeState::Active) {
            result.push_back(connection);
        }
    }
    return result;
}

NetConnection* NetServer::connection(NetConnectionId connection) {
    const auto entry = peers_.find(connection);
    return entry == peers_.end() ? nullptr : entry->second.channel.get();
}

const NetConnection* NetServer::connection(NetConnectionId connection) const {
    const auto entry = peers_.find(connection);
    return entry == peers_.end() ? nullptr : entry->second.channel.get();
}

bool NetServer::send_reliable(NetConnectionId connection,
                              std::span<const u8> payload,
                              u64 now_us) {
    NetConnection* channel = this->connection(connection);
    return channel != nullptr && channel->send_reliable(payload, now_us);
}

bool send_reliable(NetServer& server,
                   NetConnectionId connection,
                   std::span<const u8> payload,
                   u64 now_us,
                   std::string_view label) {
    NetConnection* channel = server.connection(connection);
    return channel != nullptr && channel->send_reliable(payload, now_us, label);
}

bool NetServer::send_unreliable(NetConnectionId connection,
                                std::span<const u8> payload,
                                u64 now_us) {
    NetConnection* channel = this->connection(connection);
    return channel != nullptr && channel->send_unreliable(payload, now_us);
}

bool NetServer::receive(ServerMessage& message) {
    for (auto& [connection, peer] : peers_) {
        if (peer.pending.empty()) {
            continue;
        }
        message.connection = connection;
        message.message = std::move(peer.pending.front());
        peer.pending.pop_front();
        return true;
    }
    return false;
}

} // namespace whale::net
