#pragma once

#include "whale/core/Config.h"
#include "whale/net/NetTransport.h"

#include <memory>

namespace whale::net {

// Per-endpoint outbound link quality. All peers in CI scenarios receive the
// same config unless a test deliberately makes one direction asymmetric.
// Every random draw is seeded, so a fixed call sequence replays byte-identically.
struct LoopbackConfig {
    u32 latency_ms = 0;
    u32 jitter_ms = 0;
    u32 loss_percent = 0;
    u32 duplicate_percent = 0;
    u32 reorder_percent = 0;
    u32 reorder_extra_ms = 0;
    u32 bandwidth_bytes_per_second = 0; // 0 = unlimited
    u32 mtu = static_cast<u32>(kDefaultMtu);
    u32 seed = 1;
};

class LoopbackTransport;

// Owns the virtual clock and the shared packet schedule for a set of in-process
// transports. Transports must be destroyed before the network.
class LoopbackNetwork {
public:
    explicit LoopbackNetwork(u32 seed = 1);
    ~LoopbackNetwork();

    LoopbackNetwork(const LoopbackNetwork&) = delete;
    LoopbackNetwork& operator=(const LoopbackNetwork&) = delete;

    [[nodiscard]] std::unique_ptr<LoopbackTransport> create_transport(
        const LoopbackConfig& outbound = {});

private:
    friend class LoopbackTransport;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class LoopbackTransport final : public INetTransport {
public:
    ~LoopbackTransport() override;

    LoopbackTransport(const LoopbackTransport&) = delete;
    LoopbackTransport& operator=(const LoopbackTransport&) = delete;

    [[nodiscard]] bool listen(u16 port) override;
    [[nodiscard]] NetConnectionId connect(const TransportAddress& remote) override;
    void disconnect(NetConnectionId connection) override;

    [[nodiscard]] bool send(NetConnectionId connection,
                            ChannelId channel,
                            std::span<const u8> bytes) override;

    void poll(u64 now_us) override;
    [[nodiscard]] bool receive(TransportEvent& event) override;

    [[nodiscard]] TransportAddress local_address() const override;
    [[nodiscard]] const TransportStats& stats() const override;

private:
    friend class LoopbackNetwork;
    friend struct LoopbackNetwork::Impl;
    struct Impl;
    explicit LoopbackTransport(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// (TraceAnalysis DirectSocketStream listener

// the reference code or data is copied. Whale has no sockets and no listener thread, so the
// stop/rearm state machine is modelled at the only seam that owns listener
// state: a REPEATED LoopbackTransport::listen() starts a fresh session (reciprocal
// links torn down with exactly one Disconnected delivered to each peer, this
// endpoint's queued TransportEvents and scheduled/duplicate PendingPackets
// dropped, port rebound, session generation bumped). Other endpoints' in-flight
// packets carry the generation they were scheduled under and are refused on
// delivery once it is retired;
// link ids from a retired session fail send()/connect(). NetServer.cpp is
// so the integrated equivalent is the existing stop -> start
// caller chain (stop() clears peers, start() re-invokes listen()); there is no
// literal StopListening() API here. the reference's event-leak/timeout rules have no
// loopback analogue and are deliberately NOT faked.
//
// Process-wide opt-in, default OFF: with the switch off, a single listen() and
// every later connect/send/poll are byte-identical to the legacy path (no
// generation is encoded or checked, no extra events, counters stay untouched).
// No wire/ABI/save-format change; all state is in-process diagnostics.
void set_loopback_rearm_enabled(bool enabled) noexcept;
[[nodiscard]] bool loopback_rearm_enabled() noexcept;
// Clears all six counters; keeps the opt-in flag.
void reset_loopback_rearm_stats() noexcept;
[[nodiscard]] u64 loopback_stale_events_dropped() noexcept;
[[nodiscard]] u64 loopback_stale_packets_dropped() noexcept;
[[nodiscard]] u64 loopback_stale_links_purged() noexcept;
[[nodiscard]] u64 loopback_aborted_connections() noexcept;
[[nodiscard]] u64 loopback_gen_mismatches() noexcept;
[[nodiscard]] u64 loopback_relisten_count() noexcept;

} // namespace whale::net
