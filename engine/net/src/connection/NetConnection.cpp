#include "whale/net/NetConnection.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <utility>

namespace whale::net {

namespace {

[[nodiscard]] bool sequence_newer(u32 candidate, u32 reference) {
    if (reference == 0u) {
        return true;
    }
    return static_cast<i32>(candidate - reference) > 0;
}

} // namespace

NetConnection::NetConnection(INetTransport& transport, NetConnectionId connection, u64 now_us)
    : transport_(transport), connection_(connection) {
    (void)now_us;
    stats_.congestion_window = congestion_window_;
    stats_.rtt_ms = static_cast<f64>(srtt_us_) / 1000.0;
    stats_.rto_ms = static_cast<f64>(rto_us_) / 1000.0;
}

void NetConnection::handle_event(const TransportEvent& event, u64 now_us) {
    if (event.connection != connection_) {
        return;
    }
    switch (event.type) {
        case TransportEventType::Connected:
            connected_ = true;
            break;
        case TransportEventType::Disconnected:
            connected_ = false;
            closed_ = true;
            break;
        case TransportEventType::Message:
            handle_packet(std::span<const u8>(event.data.data(), event.data.size()), now_us);
            break;
    }
}

void NetConnection::handle_packet(std::span<const u8> datagram, u64 now_us) {
    if (closed_) {
        return;
    }

    PacketHeader header;
    std::span<const u8> payload;
    if (!decode_packet(datagram, header, payload, nullptr)) {
        ++stats_.packets_rejected;
        return;
    }

    const bool reliable_flag = has_flag(header.flags, PacketFlag::Reliable);
    const bool is_reliable = header.reliable_seq != 0u;
    if (reliable_flag != is_reliable ||
        (header.channel == static_cast<u8>(ChannelId::Reliable) && !is_reliable)) {
        ++stats_.packets_rejected;
        return;
    }

    ++stats_.packets_received;
    stats_.bytes_received += datagram.size();

    process_ack(header, now_us);

    const bool newer_sequence = sequence_newer(header.sequence, last_unreliable_received_);
    if (newer_sequence) {
        last_unreliable_received_ = header.sequence;
    }

    if (header.reliable_seq != 0u) {
        process_reliable(header.reliable_seq, payload, now_us);
        return;
    }

    if (header.channel != static_cast<u8>(ChannelId::Unreliable) ||
        has_flag(header.flags, PacketFlag::AckOnly)) {
        return;
    }
    if (!newer_sequence) {
        ++stats_.duplicate_packets;
        return;
    }
    if (payload.empty()) {
        return;
    }

    NetMessage message;
    message.channel = ChannelId::Unreliable;
    message.sequence = header.sequence;
    message.payload.assign(payload.begin(), payload.end());
    deliver_received(std::move(message));
    ++stats_.unreliable_messages_received;
}

void NetConnection::deliver_received(NetMessage&& message) {
 // Every other buffer in this module is bounded; the delivery queue was the
 // one exception a remote peer could pump without limit. Drop the oldest
 // entry when the consumer falls behind - it drains from the front, so the
 // freshest state survives - and make the loss visible in the stats.
    if (received_.size() >= kReceivedBacklogLimit) {
        received_.pop_front();
        ++stats_.messages_dropped;
    }
    received_.push_back(std::move(message));
}

void NetConnection::process_ack(const PacketHeader& header, u64 now_us) {
    if (header.ack == 0u && header.ack_bits == 0u) {
        return;
    }

    std::vector<u32> acknowledged;
    acknowledged.reserve(out_reliable_.size());
    for (const auto& [sequence, message] : out_reliable_) {
        (void)message;
        if (sequence > header.ack) {
            continue;
        }
        if (sequence == header.ack) {
            acknowledged.push_back(sequence);
            continue;
        }
        const u32 distance = header.ack - sequence;
        if (distance <= kAckHistoryBits &&
            (header.ack_bits & (1u << (distance - 1u))) != 0u) {
            acknowledged.push_back(sequence);
        }
    }

    for (const u32 sequence : acknowledged) {
        const auto entry = out_reliable_.find(sequence);
        if (entry == out_reliable_.end()) {
            continue;
        }
        if (entry->second.send_count == 1u && now_us >= entry->second.first_send_us) {
            update_rtt(now_us - entry->second.first_send_us);
        }
        congestion_window_ = std::min(congestion_window_ + 1u, kMaxCongestionWindow);
        out_reliable_.erase(entry);
    }

    if (!acknowledged.empty()) {
        base_reliable_sequence_ = out_reliable_.empty()
                                      ? next_reliable_sequence_
                                      : out_reliable_.begin()->first;
    }

 // A cumulative ack is the recovery path: once the outstanding span drops
 // below the margin the single transition point clears the held flag and
 // lets data sends resume. Idempotent, so no double count.
    refresh_send_margin_state(now_us);
}

void NetConnection::process_reliable(u32 sequence,
                                     std::span<const u8> payload,
                                     u64 now_us) {
    auto deliver = [this](std::span<const u8> bytes, u32 seq) {
        if (bytes.empty()) {
            return;
        }
        NetMessage message;
        message.channel = ChannelId::Reliable;
        message.sequence = seq;
        message.payload.assign(bytes.begin(), bytes.end());
        deliver_received(std::move(message));
        ++stats_.reliable_messages_received;
    };

    if (sequence < next_reliable_contiguous_) {
        ++stats_.duplicate_packets;
    } else if (sequence == next_reliable_contiguous_) {
        deliver(payload, sequence);
        ++next_reliable_contiguous_;
        while (true) {
            const auto buffered = in_reliable_.find(next_reliable_contiguous_);
            if (buffered == in_reliable_.end()) {
                break;
            }
            deliver(std::span<const u8>(buffered->second.data(), buffered->second.size()),
                    next_reliable_contiguous_);
            in_reliable_.erase(buffered);
            ++next_reliable_contiguous_;
        }
    } else {
        if (in_reliable_.contains(sequence)) {
            ++stats_.duplicate_packets;
        } else if (in_reliable_.size() >= kReliableBacklogLimit) {
 // The reorder buffer is full. Dropping the incoming packet would
 // wedge the channel permanently: the hole it fills can never be
 // repaired (the sender keeps retransmitting into a full buffer),
 // and every later reliable message stays blocked behind it. Evict
 // the buffered sequence that is farthest ahead instead — it needs
 // the most earlier packets before it can become deliverable.
            const u32 highest = in_reliable_.rbegin()->first;
            if (sequence < highest) {
                in_reliable_.erase(highest);
                in_reliable_.emplace(sequence, std::vector<u8>(payload.begin(), payload.end()));
            }
        } else {
            in_reliable_.emplace(sequence, std::vector<u8>(payload.begin(), payload.end()));
        }
    }

 // Every reliable packet refreshes the ack, including duplicates. If a
 // duplicate did not trigger an ack, one lost ack could deadlock the sender
 // on an already-delivered gap.
    refresh_receive_ack();
    ack_pending_ = true;
    ack_due_us_ = now_us + kAckDelayUs;
}

void NetConnection::refresh_receive_ack() {
 // Ack the contiguous prefix, never the highest buffered sequence. If the
 // highest buffered sequence were acked while an earlier hole remained, the
 // hole could fall outside the 32-bit history and the sender would be stuck
 // retransmitting it forever. Cumulative ack keeps the history meaningful
 // and makes the receiver's view unambiguous.
    const u32 highest = next_reliable_contiguous_ > 0u ? next_reliable_contiguous_ - 1u : 0u;
    receive_ack_ = highest;
    receive_ack_bits_ = 0;
    for (u32 bit = 0; bit < kAckHistoryBits; ++bit) {
        if (highest <= bit + 1u) {
            break;
        }
 // Every sequence below next_reliable_contiguous_ was delivered, so its
 // history bit is set. The sender uses the bitfield to retire messages.
        receive_ack_bits_ |= (1u << bit);
    }
}

bool NetConnection::send_packet(ChannelId channel,
                                u16 flags,
                                u32 reliable_sequence,
                                std::span<const u8> payload,
                                u64 now_us) {
    (void)now_us;
 // Reject before encoding: encode_packet asserts on oversize in debug, and
 // in release an oversized payload would either fail to send (reliable:
 // stuck in the backlog forever, wedging ordered delivery) or hit the
 // transport's own limit.
    if (payload.size() > kMaxPacketBytes - kPacketHeaderSize) {
        return false;
    }
    PacketHeader header;
    header.flags = flags;
    header.protocol_hash = kNetProtocolHash;
    header.sequence = next_unreliable_sequence_++;
    header.ack = receive_ack_;
    header.ack_bits = receive_ack_bits_;
    header.reliable_seq = reliable_sequence;
    header.channel = static_cast<u8>(channel);

    const std::vector<u8> bytes = encode_packet(header, payload);
    if (bytes.size() > kMaxPacketBytes) {
        return false;
    }
    if (!transport_.send(connection_, channel, bytes)) {
        return false;
    }
    ++stats_.packets_sent;
    stats_.bytes_sent += bytes.size();
    return true;
}

bool NetConnection::send_reliable(std::span<const u8> payload, u64 now_us) {
    return send_reliable_impl(payload, now_us, {});
}

bool NetConnection::send_reliable(std::span<const u8> payload,
                                  u64 now_us,
                                  std::string_view label) {
    return send_reliable_impl(payload, now_us, label);
}

bool NetConnection::send_reliable_impl(std::span<const u8> payload,
                                       u64 now_us,
                                       std::string_view label) {
    if (!connected_ || closed_) {
        return false;
    }
    if (send_margin_holding()) {
 // Regular data sends are refused while the margin is reached; the
 // message is not even enqueued, so ordered delivery cannot be wedged.
        ++stats_.suppressed_sends;
        return false;
    }
    if (out_reliable_.size() >= kReliableBacklogLimit) {
 // Exact v1 refusal site. Diagnostics are a side effect only: return
 // value, counters and packets are unchanged.
        record_reliable_enqueue_drops(1u, label);
        return false;
    }
 // An oversized message can never be sent (encode_packet rejects it), so
 // queueing it would block every later reliable message forever: ordered
 // delivery waits for the stuck sequence. Reject up front instead.
    if (payload.size() > kMaxPacketBytes - kPacketHeaderSize) {
        return false;
    }


 // enqueue after Whale's single backlog has drained to empty. A partial
 // ack drain leaves out_reliable_ non-empty, so the episode (and its drop
 // count) is preserved across it.
    if (overflow_tracker_ && out_reliable_.empty()) {
        overflow_tracker_->info = NetReliableOverflowInfo{};
    }

    OutReliable message;
    message.sequence = next_reliable_sequence_++;
    message.payload.assign(payload.begin(), payload.end());
    message.first_send_us = now_us;
    const u32 sequence = message.sequence;
    out_reliable_.emplace(sequence, std::move(message));
    ++stats_.reliable_messages_sent;
    flush_reliable(now_us);
    refresh_send_margin_state(now_us);
    stats_.reliable_backlog = static_cast<u32>(out_reliable_.size());
    stats_.reliable_inflight = next_reliable_sequence_ - base_reliable_sequence_;
    return true;
}

void NetConnection::enable_reliable_overflow_diagnostics(NetReliableOverflowObserver observer) {
    overflow_tracker_.emplace();
    overflow_tracker_->observer = std::move(observer);
}

bool NetConnection::reliable_overflow_diagnostics_enabled() const noexcept {
    return overflow_tracker_.has_value();
}

const NetReliableOverflowInfo* NetConnection::reliable_overflow_info() const noexcept {
    if (!overflow_tracker_ || overflow_tracker_->info.dropped_enqueues == 0u) {
        return nullptr;
    }
    return &overflow_tracker_->info;
}

void NetConnection::record_reliable_enqueue_drops(u64 count, std::string_view label) {
    if (!overflow_tracker_ || count == 0u) {
        return;
    }
    ReliableOverflowTracker& tracker = *overflow_tracker_;
    const bool first_drop = tracker.info.dropped_enqueues == 0u;
    u64 remaining = count;
    if (first_drop) {
        tracker.info.first_label = std::string(label);
        tracker.info.dropped_enqueues = 1u;
        --remaining;
    }
    if (remaining != 0u &&
        tracker.info.dropped_enqueues != std::numeric_limits<u32>::max()) {
        const u64 headroom = static_cast<u64>(std::numeric_limits<u32>::max()) -
                             static_cast<u64>(tracker.info.dropped_enqueues);
        tracker.info.dropped_enqueues =
            remaining >= headroom
                ? std::numeric_limits<u32>::max()
                : static_cast<u32>(static_cast<u64>(tracker.info.dropped_enqueues) + remaining);
    }
    refresh_reliable_overflow_snapshot();
 // Rule: exactly one notification, on the 0 -> 1 transition of this episode.
    if (first_drop && tracker.observer) {
        tracker.observer(connection_, tracker.info);
    }
}

void NetConnection::refresh_reliable_overflow_snapshot() {
    if (!overflow_tracker_) {
 // Diagnostics are opt-in; nothing to refresh while they are off. The only
 // caller guards too, but this keeps the helper safe on its own.
        return;
    }
    NetReliableOverflowInfo& info = overflow_tracker_->info;
    info.backlog = static_cast<u32>(out_reliable_.size());
    info.backlog_max = kReliableBacklogLimit;
    info.unsent = 0u;
    info.unacked = 0u;
    for (const auto& [sequence, message] : out_reliable_) {
        (void)sequence;
        if (message.send_count == 0u) {
            ++info.unsent;
        } else {
            ++info.unacked;
        }
    }
 // the reference has a separate send window; Whale derives it from the outstanding
 // sequence span and the congestion window, with the single backlog as the
 // second pressure signal.
    const u32 inflight_span = next_reliable_sequence_ - base_reliable_sequence_;
    info.window_full = info.backlog >= info.backlog_max || inflight_span >= congestion_window_;
}

// ---- opt-in packet-sequence send margin ----------------
// from a read-only look at the commit; Whale has no cvar/console,
// so this is a per-connection config field. It only gates sends: no header,
// wire layout, or serialized format changes, and a zero margin is byte-identical.

bool NetConnection::send_margin_active() const noexcept {
    return send_margin_ != 0u && send_margin_enabled_ && !internal_ack_mode_;
}

bool NetConnection::send_margin_holding() const noexcept {
    return send_margin_active() && send_margin_reached_;
}

usize NetConnection::send_byte_budget() const noexcept {
 // A byte-budget query must report no capacity while data sends are held.
    return send_margin_holding() ? 0u : static_cast<usize>(kMaxPacketBytes);
}

void NetConnection::set_send_margin(u32 margin) {
    if (!can_send_with_margin(kSendMarginSequenceLength, margin)) {
 // Wrap safety first: clamp and record a diagnostic rather than accept a
 // margin that would make the signed "newer" comparison ambiguous or
 // leave less than one full history window before the wrap point.
        send_margin_diagnostic_ =
            "send margin clamped: sequence_length + 1 + margin >= SeqNumberHalf";
        margin = kMaxSendMargin;
    } else {
        send_margin_diagnostic_.clear();
    }
    send_margin_ = margin;
    refresh_send_margin_state(0);
}

void NetConnection::set_send_margin_enabled(bool enabled) {
    if (send_margin_enabled_ == enabled) {
        return;
    }
    send_margin_enabled_ = enabled;
    refresh_send_margin_state(0);
}

void NetConnection::set_internal_ack_mode(bool enabled) {
    if (internal_ack_mode_ == enabled) {
        return;
    }
    internal_ack_mode_ = enabled;
    refresh_send_margin_state(0);
}

void NetConnection::set_send_margin_observer(NetSendMarginObserver observer) {
    send_margin_observer_ = std::move(observer);
}

void NetConnection::refresh_send_margin_state(u64 now_us) {
 // Whale's only acknowledged sequence space is the reliable ordered channel,
 // so "outstanding unacked sequences" is the cumulative-ack span
 // (next_reliable_sequence_ - base_reliable_sequence_), not the reference's all-packet
 // sequence span. Unsolicited unreliable packets are not acknowledged here.
    const u32 outstanding = next_reliable_sequence_ - base_reliable_sequence_;
    const bool reached = send_margin_active() && outstanding >= send_margin_;
    if (reached == send_margin_reached_) {
        return;
    }
    send_margin_reached_ = reached;
    ++stats_.send_margin_transitions;
    if (send_margin_observer_) {
        send_margin_observer_(connection_, reached);
    }
    if (reached) {
 // Arm the single liveness probe from the exact entry instant.
        next_send_margin_probe_us_ = now_us + kSendMarginProbeIntervalUs;
    }
}

bool NetConnection::send_unreliable(std::span<const u8> payload, u64 now_us) {
    if (!connected_ || closed_) {
        return false;
    }
    if (send_margin_holding()) {
        ++stats_.suppressed_sends;
        return false;
    }
    ++stats_.unreliable_messages_sent;
    return send_packet(ChannelId::Unreliable, 0u, 0u, payload, now_us);
}

void NetConnection::send_reliable_message(OutReliable& message, u64 now_us) {
    if (send_packet(ChannelId::Reliable,
                    static_cast<u16>(PacketFlag::Reliable),
                    message.sequence,
                    std::span<const u8>(message.payload.data(), message.payload.size()),
                    now_us)) {
        if (message.send_count == 0u) {
            message.first_send_us = now_us;
        }
        message.last_send_us = now_us;
        ++message.send_count;
    }
}

void NetConnection::flush_reliable(u64 now_us) {
    if (send_margin_holding()) {
 // Funnel gate: poll -> ack -> flush_reliable -> send_packet. Unsqueued
 // messages stay in the backlog and are flushed on recovery; retrying
 // them here would still be a regular data send while held back.
        return;
    }
    if (out_reliable_.empty()) {
        base_reliable_sequence_ = next_reliable_sequence_;
        return;
    }
    const u32 window_end = base_reliable_sequence_ + congestion_window_;
    for (auto& [sequence, message] : out_reliable_) {
        if (message.send_count != 0u) {
            continue;
        }
        if (sequence >= window_end) {
            break;
        }
        send_reliable_message(message, now_us);
    }
}

void NetConnection::send_ack_packet(u64 now_us) {
    send_packet(ChannelId::Unreliable,
                static_cast<u16>(PacketFlag::AckOnly),
                0u,
                std::span<const u8>(),
                now_us);
}

void NetConnection::poll(u64 now_us) {
    if (closed_ || !connected_) {
        return;
    }

    const bool holding = send_margin_holding();

 // Retransmits are regular data sends: suppressed while held back. The
 // cumulative acks that clear the state arrive through handle_event, not
 // from these retries.
    bool retransmitted = false;
    if (!holding) {
        for (auto& [sequence, message] : out_reliable_) {
            (void)sequence;
            if (message.send_count == 0u) {
                continue;
            }
            if (now_us >= message.last_send_us + rto_us_) {
                send_reliable_message(message, now_us);
                ++stats_.reliable_retransmits;
                congestion_window_ = std::max(congestion_window_ / 2u, kMinCongestionWindow);
                retransmitted = true;
                break;
            }
        }
        if (retransmitted) {
            rto_us_ = std::min(rto_us_ * 2u, kMaxRtoUs);
        }
    }

    if (holding) {
 // Only ack-only / datagram-less liveness traffic may proceed, coalesced
 // to at most one probe per interval (armed at hold-back entry).
        if (now_us >= next_send_margin_probe_us_) {
            send_ack_packet(now_us);
            ++stats_.send_margin_probes;
            next_send_margin_probe_us_ = now_us + kSendMarginProbeIntervalUs;
            ack_pending_ = false;
            ack_due_us_ = 0;
        }
    } else if (ack_pending_ && now_us >= ack_due_us_) {
        send_ack_packet(now_us);
        ack_pending_ = false;
        ack_due_us_ = 0;
    }

    flush_reliable(now_us);
    stats_.congestion_window = congestion_window_;
    stats_.reliable_backlog = static_cast<u32>(out_reliable_.size());
    stats_.reliable_inflight = next_reliable_sequence_ - base_reliable_sequence_;
    stats_.rtt_ms = static_cast<f64>(srtt_us_) / 1000.0;
    stats_.rto_ms = static_cast<f64>(rto_us_) / 1000.0;
}

void NetConnection::update_rtt(u64 sample_us) {
    constexpr u64 kIgnoreAboveUs = 5'000'000;
    if (sample_us == 0u || sample_us > kIgnoreAboveUs) {
        return;
    }
    const u64 delta = sample_us > srtt_us_ ? sample_us - srtt_us_ : srtt_us_ - sample_us;
    srtt_us_ = (srtt_us_ * 7u + sample_us) / 8u;
    rtt_variance_us_ = (rtt_variance_us_ * 3u + delta) / 4u;
    rto_us_ = srtt_us_ + 4u * rtt_variance_us_;
    rto_us_ = std::clamp(rto_us_, kMinRtoUs, kMaxRtoUs);
    ++stats_.rtt_samples;
    stats_.rtt_ms = static_cast<f64>(srtt_us_) / 1000.0;
    stats_.rto_ms = static_cast<f64>(rto_us_) / 1000.0;
}

bool NetConnection::receive(NetMessage& message) {
    if (received_.empty()) {
        return false;
    }
    message = std::move(received_.front());
    received_.pop_front();
    return true;
}

} // namespace whale::net
