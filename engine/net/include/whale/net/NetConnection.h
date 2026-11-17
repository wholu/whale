#pragma once

#include "whale/core/Config.h"
#include "whale/net/NetConfig.h"
#include "whale/net/NetPacket.h"
#include "whale/net/NetTransport.h"

#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::net {

struct NetMessage {
    ChannelId channel = ChannelId::Unreliable;
    u32 sequence = 0;
    std::vector<u8> payload;
};

struct NetConnectionStats {
    u64 bytes_sent = 0;
    u64 bytes_received = 0;
    u64 packets_sent = 0;
    u64 packets_received = 0;
    u64 packets_rejected = 0;
    u64 duplicate_packets = 0;
 // Deliveries that were dropped because the application-facing receive
 // queue sat at kReceivedBacklogLimit (drop-oldest).
    u64 messages_dropped = 0;
    u64 reliable_messages_sent = 0;
    u64 reliable_messages_received = 0;
    u64 reliable_retransmits = 0;
    u64 unreliable_messages_sent = 0;
    u64 unreliable_messages_received = 0;
    u64 rtt_samples = 0;
    f64 rtt_ms = 0.0;
    f64 rto_ms = 0.0;
    u32 congestion_window = kInitialCongestionWindow;
    u32 reliable_backlog = 0;
    u32 reliable_inflight = 0;
 // Additive opt-in send-margin counters. All stay at zero while the margin
 // is 0 / disabled / internal-ack, so a default connection is unchanged.
    u64 suppressed_sends = 0;       // data sends refused while held back
    u64 send_margin_probes = 0;     // ack-only liveness probes sent while held
    u32 send_margin_transitions = 0; // one per entry and one per exit
};

// ("Iris: log the connection/object/RPC
// when a reliable RPC is dropped because its attachment queue is full") was
// this is, not copied. Whale has a single ordered
// reliable backlog where the reference has a pre-queue plus a send window, so "starts
// filling" maps to the first accepted enqueue after the backlog drains to
// empty, and window_full is derived from the backlog/congestion state.
struct NetReliableOverflowInfo {
 // Saturating count of refused enqueues in the current episode.
    u32 dropped_enqueues = 0;
    u32 backlog = 0;
    u32 backlog_max = kReliableBacklogLimit;
    u32 unsent = 0;  // queued, not yet sent (send_count == 0)
    u32 unacked = 0; // sent, not yet acknowledged (send_count > 0)
    bool window_full = false;
 // Label of the first refused enqueue in this episode; empty when the
 // unlabelled send_reliable overload was used.
    std::string first_label;
};

using NetReliableOverflowObserver =
    std::function<void(NetConnectionId, const NetReliableOverflowInfo&)>;

// Fired once on entry (entered == true) and once on exit of the held-back
// state. Purely diagnostic, never called while the limiter is inactive, and
// never more than once per transition. The matching saturating count lives in
// NetConnectionStats::send_margin_transitions ("transition log count").
using NetSendMarginObserver = std::function<void(NetConnectionId, bool entered)>;

// A sequenced/reliable connection over a datagram transport. The owner drains
// transport events and calls handle_event; poll() runs timers, retransmits, and
// flushes acknowledgements. No thread may touch the connection concurrently.
class NetConnection {
public:
    NetConnection(INetTransport& transport, NetConnectionId connection, u64 now_us);
    ~NetConnection() = default;

    NetConnection(const NetConnection&) = delete;
    NetConnection& operator=(const NetConnection&) = delete;

    void handle_event(const TransportEvent& event, u64 now_us);
    void poll(u64 now_us);

 // Reliable messages are ordered and retransmitted until acknowledged.
 // Returns false when the 512-entry backlog is full.
    [[nodiscard]] bool send_reliable(std::span<const u8> payload, u64 now_us);
 // Additive overload: same send path, the label is only read by the opt-in
 // overflow diagnostic (it never affects the wire bytes or the counters).
    [[nodiscard]] bool send_reliable(std::span<const u8> payload,
                                     u64 now_us,
                                     std::string_view label);
    [[nodiscard]] bool send_unreliable(std::span<const u8> payload, u64 now_us);

 // Opt-in, default off. Enabling installs a side tracker and, optionally,
 // an observer notified once when an episode's first enqueue is refused.
 // With no enabled tracker every send path stays byte-identical to v1.
    void enable_reliable_overflow_diagnostics(NetReliableOverflowObserver observer = {});
    [[nodiscard]] bool reliable_overflow_diagnostics_enabled() const noexcept;
 // Null unless diagnostics are enabled and the current episode has drops.
    [[nodiscard]] const NetReliableOverflowInfo* reliable_overflow_info() const noexcept;

 // Records refused reliable enqueues. The send path calls this with
 // count == 1 at the exact refusal site; the batch form is a seam so the
 // saturating counter can cross UINT32_MAX without billions of enqueues.
 // No-op unless diagnostics are enabled.
    void record_reliable_enqueue_drops(u64 count, std::string_view label = {});

 // ---- opt-in packet-sequence send margin -------------

 // no reference-style cvar/console, so this is a per-connection config field. It is
 // a pure send gate: no wire layout, header, or serialized-format change,
 // and margin == 0 keeps every path byte-identical to v1.
 //
 // 0 (default) disables the limiter. An unsafe request (one that fails
 // can_send_with_margin(kSendMarginSequenceLength, margin)) is clamped to
 // kMaxSendMargin and the reason is recorded in send_margin_diagnostic().
    void set_send_margin(u32 margin);
    [[nodiscard]] u32 send_margin() const noexcept { return send_margin_; }
    [[nodiscard]] u32 send_margin_sequence_length() const noexcept {
        return kSendMarginSequenceLength;
    }
 // True only when margin != 0, not explicitly disabled, and not in
 // internal-ack mode.
    [[nodiscard]] bool send_margin_active() const noexcept;
 // The held-back state flag. Always false while inactive.
    [[nodiscard]] bool send_margin_reached() const noexcept { return send_margin_reached_; }
    [[nodiscard]] bool send_margin_holding() const noexcept;
 // A byte-budget query for the send funnel: 0 while held back (no regular
 // data may be queued), otherwise the normal per-packet ceiling.
    [[nodiscard]] usize send_byte_budget() const noexcept;
    [[nodiscard]] std::string_view send_margin_diagnostic() const noexcept {
        return send_margin_diagnostic_;
    }
 // Explicit bypass, independent of the margin value.
    void set_send_margin_enabled(bool enabled);
    [[nodiscard]] bool send_margin_enabled() const noexcept { return send_margin_enabled_; }
 // Replay/internal-ack connections have no unacked wire sequences: bypass.
    void set_internal_ack_mode(bool enabled);
    [[nodiscard]] bool internal_ack_mode() const noexcept { return internal_ack_mode_; }
    void set_send_margin_observer(NetSendMarginObserver observer);

    [[nodiscard]] bool receive(NetMessage& message);
    [[nodiscard]] bool connected() const noexcept { return connected_; }
    [[nodiscard]] bool closed() const noexcept { return closed_; }
    [[nodiscard]] NetConnectionId id() const noexcept { return connection_; }
    [[nodiscard]] const NetConnectionStats& stats() const noexcept { return stats_; }

private:
    struct OutReliable {
        u32 sequence = 0;
        std::vector<u8> payload;
        u64 first_send_us = 0;
        u64 last_send_us = 0;
        u32 send_count = 0;
    };

    struct ReliableOverflowTracker {
        NetReliableOverflowInfo info; // dropped_enqueues == 0 means "no episode"
        NetReliableOverflowObserver observer;
    };

    bool send_reliable_impl(std::span<const u8> payload, u64 now_us, std::string_view label);
    void refresh_reliable_overflow_snapshot();

 // Single transition point: recompute the held flag from the outstanding
 // reliable sequence span and fire the observer only when it actually flips.
 // Every caller passes the current time so a probe interval can start at
 // the exact entry instant.
    void refresh_send_margin_state(u64 now_us);

    void handle_packet(std::span<const u8> datagram, u64 now_us);
    void process_ack(const PacketHeader& header, u64 now_us);
    void process_reliable(u32 sequence, std::span<const u8> payload, u64 now_us);
 // Appends to received_ under the kReceivedBacklogLimit budget: a full
 // queue drops its oldest entry (the consumer drains front first) and
 // counts the loss in stats().messages_dropped.
    void deliver_received(NetMessage&& message);
    void refresh_receive_ack();
    void flush_reliable(u64 now_us);
    void send_reliable_message(OutReliable& message, u64 now_us);
    bool send_packet(ChannelId channel,
                     u16 flags,
                     u32 reliable_sequence,
                     std::span<const u8> payload,
                     u64 now_us);
    void send_ack_packet(u64 now_us);
    void update_rtt(u64 sample_us);

    INetTransport& transport_;
    NetConnectionId connection_ = kInvalidConnection;
    bool connected_ = true;
    bool closed_ = false;

    u32 next_reliable_sequence_ = 1;
    u32 base_reliable_sequence_ = 1;
    u32 next_unreliable_sequence_ = 1;
    u32 last_unreliable_received_ = 0;
    u32 next_reliable_contiguous_ = 1;

    u32 receive_ack_ = 0;
    u32 receive_ack_bits_ = 0;

    u32 congestion_window_ = kInitialCongestionWindow;
    u64 srtt_us_ = kInitialSrttUs;
    u64 rtt_variance_us_ = kInitialRttVarUs;
    u64 rto_us_ = kInitialRtoUs;

    bool ack_pending_ = false;
    u64 ack_due_us_ = 0;

    std::map<u32, OutReliable> out_reliable_;
    std::map<u32, std::vector<u8>> in_reliable_;
    std::deque<NetMessage> received_;
    NetConnectionStats stats_;
 // Side tracker: empty while the diagnostic is opted out, so no v1 path
 // pays for it and no existing public type changes.
    std::optional<ReliableOverflowTracker> overflow_tracker_;

 // Opt-in send margin. Margin 0 is the v1 path; the remaining fields are
 // inert until a non-zero, enabled, non-internal-ack margin is configured.
    u32 send_margin_ = 0;
    bool send_margin_enabled_ = true;
    bool internal_ack_mode_ = false;
    bool send_margin_reached_ = false;
    u64 next_send_margin_probe_us_ = 0;
    std::string send_margin_diagnostic_;
    NetSendMarginObserver send_margin_observer_;
};

// Additive labeled send paths for the server/client facades. Declared here so
// their headers stay untouched; defined alongside each facade's send_reliable.
class NetServer;
class NetClient;

[[nodiscard]] bool send_reliable(NetServer& server,
                                 NetConnectionId connection,
                                 std::span<const u8> payload,
                                 u64 now_us,
                                 std::string_view label);
[[nodiscard]] bool send_reliable(NetClient& client,
                                 std::span<const u8> payload,
                                 u64 now_us,
                                 std::string_view label);

} // namespace whale::net
