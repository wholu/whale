#include "whale/net/NetLoopback.h"

#include "whale/net/NetHandshake.h"

#include <algorithm>
#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace whale::net {

namespace {

struct PendingPacket {
    u64 deliver_us = 0;
    u64 order = 0;
    LoopbackTransport* destination = nullptr;
    NetConnectionId destination_connection = kInvalidConnection;
    LoopbackTransport* source_transport = nullptr;
    TransportAddress source{};
    ChannelId channel = ChannelId::Unreliable;
    std::vector<u8> bytes;
    // Session generation captured when the packet was scheduled. Only read
    // while the rearm gate is on; legacy packets keep the default 0.
    u64 generation = 0;
};

[[nodiscard]] u64 splitmix64(u64& state) {
    state += 0x9E3779B97F4A7C15ull;
    u64 value = state;
    value = (value ^ (value >> 30u)) * 0xBF58476D1CE4E5B9ull;
    value = (value ^ (value >> 27u)) * 0x94D049BB133111EBull;
    return value ^ (value >> 31u);
}

[[nodiscard]] bool roll_percent(u64 value, u32 percent) {
    return percent != 0u && (value % 100u) < percent;
}

// Process-wide rearm diagnostics, at the loopback
// listen seam). Default OFF; the legacy paths never touch these atomics.
std::atomic<bool> g_loopback_rearm_enabled{false};
std::atomic<u64> g_stale_events_dropped{0};
std::atomic<u64> g_stale_packets_dropped{0};
std::atomic<u64> g_stale_links_purged{0};
std::atomic<u64> g_aborted_connections{0};
std::atomic<u64> g_gen_mismatches{0};
std::atomic<u64> g_relisten_count{0};

} // namespace

struct LoopbackTransport::Impl {
    struct Link {
        NetConnectionId local = kInvalidConnection;
        NetConnectionId remote = kInvalidConnection;
        TransportAddress remote_address{};
        LoopbackTransport* peer = nullptr;
        u64 generation = 0; // session that minted this link; ignored when gate is off
    };

    [[nodiscard]] u64 next_random() { return splitmix64(rng_state); }

    LoopbackNetwork::Impl* network = nullptr;
    u32 index = 0;
    LoopbackConfig config{};
    u64 rng_state = 0;
    u16 bound_port = 0;
    bool listening = false;
    NetConnectionId next_connection = 1;
    std::map<NetConnectionId, Link> links;
    std::deque<TransportEvent> events;
    TransportStats stats;
    u64 now_us = 0;
    u64 link_free_us = 0;
};

struct LoopbackNetwork::Impl {
    ~Impl() {
        for (LoopbackTransport* transport : transports) {
            if (transport != nullptr && transport->impl_ != nullptr) {
                transport->impl_->network = nullptr;
            }
        }
    }

    u32 seed = 1;
    u32 next_index = 0;
    u64 next_order = 0;
    u64 session_generation = 0; // bumped by a gated re-listen; never touched when off
    std::vector<LoopbackTransport*> transports;
    std::vector<PendingPacket> pending;
};

LoopbackNetwork::LoopbackNetwork(u32 seed) : impl_(std::make_unique<Impl>()) {
    impl_->seed = seed;
}

LoopbackNetwork::~LoopbackNetwork() = default;

std::unique_ptr<LoopbackTransport> LoopbackNetwork::create_transport(
    const LoopbackConfig& outbound) {
    auto transport_impl = std::make_unique<LoopbackTransport::Impl>();
    transport_impl->network = impl_.get();
    transport_impl->index = impl_->next_index++;
    transport_impl->config = outbound;
    transport_impl->bound_port = static_cast<u16>(32000u + transport_impl->index);
    transport_impl->rng_state = mix_u64(static_cast<u64>(impl_->seed) ^
                                        (static_cast<u64>(transport_impl->index) << 32u) ^
                                        static_cast<u64>(outbound.seed));

    // Raw new on purpose: the constructor is private (factory-only, friend is
    // LoopbackNetwork), so make_unique cannot reach it. Ownership transfers to
    // the returned unique_ptr immediately.
    auto transport =
        std::unique_ptr<LoopbackTransport>(new LoopbackTransport(std::move(transport_impl)));
    impl_->transports.push_back(transport.get());
    return transport;
}

LoopbackTransport::LoopbackTransport(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

LoopbackTransport::~LoopbackTransport() {
    if (impl_ == nullptr || impl_->network == nullptr) {
        return;
    }
    // Peers hold a raw back-pointer in their reciprocal link and scheduled
    // packets hold a raw destination pointer. Break both before this endpoint's
    // storage goes away; otherwise a later peer send/disconnect or poll touches
    // a destroyed object.
    for (const auto& [connection, link] : impl_->links) {
        (void)connection;
        if (link.peer != nullptr && link.peer != this && link.peer->impl_ != nullptr) {
            // Tell the peer the connection died. Without this event a server
            // keeps the peer in its peer table forever: the link is gone
            // (sends fail) but no Disconnected ever arrives, so the client
            // slot it occupied is leaked until the process exits.
            TransportEvent peer_event;
            peer_event.type = TransportEventType::Disconnected;
            peer_event.connection = link.remote;
            peer_event.remote = TransportAddress::loopback(impl_->bound_port);
            link.peer->impl_->events.push_back(std::move(peer_event));
            link.peer->impl_->links.erase(link.remote);
        }
    }
    impl_->links.clear();

    std::vector<PendingPacket>& pending = impl_->network->pending;
    pending.erase(std::remove_if(pending.begin(), pending.end(),
                                 [this](const PendingPacket& packet) {
                                     return packet.destination == this;
                                 }),
                  pending.end());

    std::vector<LoopbackTransport*>& transports = impl_->network->transports;
    transports.erase(std::remove(transports.begin(), transports.end(), this), transports.end());
}

bool LoopbackTransport::listen(u16 port) {
    if (impl_->network == nullptr || port == 0u) {
        return false;
    }
    for (LoopbackTransport* other : impl_->network->transports) {
        if (other == this || other->impl_ == nullptr) {
            continue;
        }
        if (other->impl_->listening && other->impl_->bound_port == port) {
            return false;
        }
    }

    if (loopback_rearm_enabled() && impl_->listening) {
        // Fresh session: retire every link this endpoint owns before rebinding.
        // One Disconnected per peer is enough -- the reciprocal link id is the
        // peer's local connection, and the peer must re-handshake regardless of
        // how many old links it had.
        ++impl_->network->session_generation;
        std::vector<LoopbackTransport*> notified;
        for (auto iterator = impl_->links.begin(); iterator != impl_->links.end();) {
            Impl::Link link = iterator->second;
            iterator = impl_->links.erase(iterator);
            g_stale_links_purged.fetch_add(1u, std::memory_order_relaxed);
            if (link.peer != nullptr && link.peer->impl_ != nullptr) {
                const auto peer_entry = link.peer->impl_->links.find(link.remote);
                if (peer_entry != link.peer->impl_->links.end()) {
                    link.peer->impl_->links.erase(peer_entry);
                    g_stale_links_purged.fetch_add(1u, std::memory_order_relaxed);
                }
                if (std::find(notified.begin(), notified.end(), link.peer) == notified.end()) {
                    notified.push_back(link.peer);
                    TransportEvent peer_event;
                    peer_event.type = TransportEventType::Disconnected;
                    peer_event.connection = link.remote;
                    peer_event.remote = TransportAddress::loopback(port);
                    link.peer->impl_->events.push_back(std::move(peer_event));
                }
            }
        }

        g_stale_events_dropped.fetch_add(static_cast<u64>(impl_->events.size()),
                                         std::memory_order_relaxed);
        impl_->events.clear();

        // Both halves of this endpoint's schedule are stale: packets waiting in
        // its inbox and packets/duplicates it scheduled before the rearm. Other
        // endpoints' in-flight packets survive but carry the retired generation
        // and are refused on delivery by poll() below.
        std::vector<PendingPacket>& pending = impl_->network->pending;
        for (const PendingPacket& packet : pending) {
            if (packet.destination == this || packet.source_transport == this) {
                g_stale_packets_dropped.fetch_add(1u, std::memory_order_relaxed);
            }
        }
        pending.erase(std::remove_if(pending.begin(), pending.end(),
                                     [this](const PendingPacket& packet) {
                                         return packet.destination == this ||
                                                packet.source_transport == this;
                                     }),
                      pending.end());

        g_relisten_count.fetch_add(1u, std::memory_order_relaxed);
    }

    impl_->listening = true;
    impl_->bound_port = port;
    return true;
}

NetConnectionId LoopbackTransport::connect(const TransportAddress& remote) {
    if (impl_->network == nullptr || !remote.valid()) {
        return kInvalidConnection;
    }

    // live listen() cannot open a link. No link/event is created anywhere.
    if (loopback_rearm_enabled() && !impl_->listening) {
        g_aborted_connections.fetch_add(1u, std::memory_order_relaxed);
        return kInvalidConnection;
    }

    LoopbackTransport* destination = nullptr;
    for (LoopbackTransport* candidate : impl_->network->transports) {
        if (candidate == this || candidate->impl_ == nullptr) {
            continue;
        }
        if (candidate->impl_->listening && candidate->impl_->bound_port == remote.port) {
            destination = candidate;
            break;
        }
    }
    if (destination == nullptr) {
        return kInvalidConnection;
    }

    const NetConnectionId local_id = impl_->next_connection++;
    const NetConnectionId remote_id = destination->impl_->next_connection++;

    Impl::Link local_link;
    local_link.local = local_id;
    local_link.remote = remote_id;
    local_link.remote_address = TransportAddress::loopback(destination->impl_->bound_port);
    local_link.peer = destination;
    local_link.generation = impl_->network->session_generation;
    impl_->links.emplace(local_id, local_link);

    Impl::Link remote_link;
    remote_link.local = remote_id;
    remote_link.remote = local_id;
    remote_link.remote_address = TransportAddress::loopback(impl_->bound_port);
    remote_link.peer = this;
    remote_link.generation = impl_->network->session_generation;
    destination->impl_->links.emplace(remote_id, remote_link);

    TransportEvent local_event;
    local_event.type = TransportEventType::Connected;
    local_event.connection = local_id;
    local_event.remote = local_link.remote_address;
    impl_->events.push_back(std::move(local_event));

    TransportEvent remote_event;
    remote_event.type = TransportEventType::Connected;
    remote_event.connection = remote_id;
    remote_event.remote = remote_link.remote_address;
    destination->impl_->events.push_back(std::move(remote_event));

    return local_id;
}

void LoopbackTransport::disconnect(NetConnectionId connection) {
    const auto entry = impl_->links.find(connection);
    if (entry == impl_->links.end()) {
        return;
    }
    Impl::Link link = entry->second;
    impl_->links.erase(entry);

    TransportEvent local_event;
    local_event.type = TransportEventType::Disconnected;
    local_event.connection = connection;
    local_event.remote = link.remote_address;
    impl_->events.push_back(std::move(local_event));

    if (link.peer != nullptr && link.peer->impl_ != nullptr) {
        const auto peer_entry = link.peer->impl_->links.find(link.remote);
        if (peer_entry != link.peer->impl_->links.end()) {
            link.peer->impl_->links.erase(peer_entry);
        }
        TransportEvent peer_event;
        peer_event.type = TransportEventType::Disconnected;
        peer_event.connection = link.remote;
        peer_event.remote = TransportAddress::loopback(impl_->bound_port);
        link.peer->impl_->events.push_back(std::move(peer_event));
    }
}

bool LoopbackTransport::send(NetConnectionId connection,
                             ChannelId channel,
                             std::span<const u8> bytes) {
    if (impl_->network == nullptr) {
        return false;
    }
    auto entry = impl_->links.find(connection);
    if (entry == impl_->links.end()) {
        return false;
    }
    // Defensive: a link minted before the last rearm must never send, even if
    // something retained its id. Normal rearm already erases it on both sides.
    if (loopback_rearm_enabled() &&
        entry->second.generation != impl_->network->session_generation) {
        impl_->links.erase(entry);
        g_stale_links_purged.fetch_add(1u, std::memory_order_relaxed);
        return false;
    }
    const Impl::Link& link = entry->second;
    if (bytes.size() > impl_->config.mtu || bytes.size() > kMaxPacketBytes) {
        ++impl_->stats.packets_too_large;
        return false;
    }

    ++impl_->stats.packets_sent;
    impl_->stats.bytes_sent += bytes.size();

    const LoopbackConfig& config = impl_->config;
    const u64 loss_roll = impl_->next_random();
    const u64 jitter_roll = impl_->next_random();
    const u64 duplicate_roll = impl_->next_random();
    const u64 reorder_roll = impl_->next_random();
    const u64 duplicate_jitter_roll = impl_->next_random();

    if (roll_percent(loss_roll, config.loss_percent)) {
        ++impl_->stats.packets_dropped;
        return true;
    }

    u64 delay_us = static_cast<u64>(config.latency_ms) * 1000u;
    if (config.jitter_ms != 0u) {
        delay_us += (jitter_roll % (static_cast<u64>(config.jitter_ms) + 1u)) * 1000u;
    }
    if (config.reorder_percent != 0u &&
        (reorder_roll % 100u) < config.reorder_percent) {
        const u32 extra_ms = config.reorder_extra_ms != 0u
                                 ? config.reorder_extra_ms
                                 : config.jitter_ms + 1u;
        delay_us += static_cast<u64>(extra_ms) * 1000u;
    }
    if (config.bandwidth_bytes_per_second != 0u) {
        const u64 cost_us =
            (static_cast<u64>(bytes.size()) * 1'000'000u) / config.bandwidth_bytes_per_second;
        const u64 start_us = std::max(impl_->now_us, impl_->link_free_us);
        impl_->link_free_us = start_us + cost_us;
        delay_us += impl_->link_free_us - impl_->now_us;
    }

    PendingPacket packet;
    packet.deliver_us = impl_->now_us + delay_us;
    packet.order = impl_->network->next_order++;
    packet.destination = link.peer;
    packet.destination_connection = link.remote;
    packet.source_transport = this;
    packet.source = TransportAddress::loopback(impl_->bound_port);
    packet.channel = channel;
    packet.bytes.assign(bytes.begin(), bytes.end());
    packet.generation = impl_->network->session_generation;
    impl_->network->pending.push_back(std::move(packet));

    if (roll_percent(duplicate_roll, config.duplicate_percent)) {
        ++impl_->stats.packets_duplicated;
        PendingPacket duplicate;
        duplicate.deliver_us = impl_->now_us + delay_us + 1000u +
                               (duplicate_jitter_roll % (static_cast<u64>(config.jitter_ms) + 1u)) *
                                   1000u;
        duplicate.order = impl_->network->next_order++;
        duplicate.destination = link.peer;
        duplicate.destination_connection = link.remote;
        duplicate.source_transport = this;
        duplicate.source = TransportAddress::loopback(impl_->bound_port);
        duplicate.channel = channel;
        duplicate.bytes.assign(bytes.begin(), bytes.end());
        duplicate.generation = impl_->network->session_generation;
        impl_->network->pending.push_back(std::move(duplicate));
    }

    return true;
}

void LoopbackTransport::poll(u64 now_us) {
    if (impl_->network == nullptr) {
        return;
    }
    if (now_us < impl_->now_us) {
        now_us = impl_->now_us;
    }
    impl_->now_us = now_us;

    std::vector<PendingPacket>& pending = impl_->network->pending;
    std::vector<PendingPacket> ready;
    for (PendingPacket& packet : pending) {
        if (packet.destination == this && packet.deliver_us <= now_us) {
            ready.push_back(std::move(packet));
        }
    }
    pending.erase(std::remove_if(pending.begin(),
                                 pending.end(),
                                 [this, now_us](const PendingPacket& packet) {
                                     return packet.destination == this &&
                                            packet.deliver_us <= now_us;
                                 }),
                  pending.end());

    std::sort(ready.begin(), ready.end(), [](const PendingPacket& lhs, const PendingPacket& rhs) {
        if (lhs.deliver_us != rhs.deliver_us) {
            return lhs.deliver_us < rhs.deliver_us;
        }
        return lhs.order < rhs.order;
    });

    for (PendingPacket& packet : ready) {
        // The packet is already out of the shared queue; a generation retired
        // by a re-listen must never reach the new session's event inbox.
        if (loopback_rearm_enabled() &&
            packet.generation != impl_->network->session_generation) {
            g_gen_mismatches.fetch_add(1u, std::memory_order_relaxed);
            g_stale_packets_dropped.fetch_add(1u, std::memory_order_relaxed);
            continue;
        }
        TransportEvent event;
        event.type = TransportEventType::Message;
        event.connection = packet.destination_connection;
        event.remote = packet.source;
        event.channel = packet.channel;
        event.data = std::move(packet.bytes);
        ++impl_->stats.packets_received;
        impl_->stats.bytes_received += event.data.size();
        impl_->events.push_back(std::move(event));
    }
}

bool LoopbackTransport::receive(TransportEvent& event) {
    if (impl_->events.empty()) {
        return false;
    }
    event = std::move(impl_->events.front());
    impl_->events.pop_front();
    return true;
}

TransportAddress LoopbackTransport::local_address() const {
    return TransportAddress::loopback(impl_->bound_port);
}

const TransportStats& LoopbackTransport::stats() const {
    return impl_->stats;
}

void set_loopback_rearm_enabled(bool enabled) noexcept {
    g_loopback_rearm_enabled.store(enabled, std::memory_order_relaxed);
}

bool loopback_rearm_enabled() noexcept {
    return g_loopback_rearm_enabled.load(std::memory_order_relaxed);
}

void reset_loopback_rearm_stats() noexcept {
    g_stale_events_dropped.store(0u, std::memory_order_relaxed);
    g_stale_packets_dropped.store(0u, std::memory_order_relaxed);
    g_stale_links_purged.store(0u, std::memory_order_relaxed);
    g_aborted_connections.store(0u, std::memory_order_relaxed);
    g_gen_mismatches.store(0u, std::memory_order_relaxed);
    g_relisten_count.store(0u, std::memory_order_relaxed);
}

u64 loopback_stale_events_dropped() noexcept {
    return g_stale_events_dropped.load(std::memory_order_relaxed);
}

u64 loopback_stale_packets_dropped() noexcept {
    return g_stale_packets_dropped.load(std::memory_order_relaxed);
}

u64 loopback_stale_links_purged() noexcept {
    return g_stale_links_purged.load(std::memory_order_relaxed);
}

u64 loopback_aborted_connections() noexcept {
    return g_aborted_connections.load(std::memory_order_relaxed);
}

u64 loopback_gen_mismatches() noexcept {
    return g_gen_mismatches.load(std::memory_order_relaxed);
}

u64 loopback_relisten_count() noexcept {
    return g_relisten_count.load(std::memory_order_relaxed);
}

} // namespace whale::net
