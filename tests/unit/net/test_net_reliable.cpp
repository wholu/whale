#include "whale/net/NetBitStream.h"
#include "whale/net/NetClient.h"
#include "whale/net/NetConnection.h"
#include "whale/net/NetLoopback.h"
#include "whale/net/NetServer.h"

#include "test_framework.h"

#include <limits>
#include <memory>
#include <vector>

namespace {

using namespace whale;
using namespace whale::net;

struct ConnectionPair {
    std::unique_ptr<LoopbackTransport> left;
    std::unique_ptr<LoopbackTransport> right;
    std::unique_ptr<NetConnection> left_connection;
    std::unique_ptr<NetConnection> right_connection;
    NetConnectionId left_id = kInvalidConnection;
    NetConnectionId right_id = kInvalidConnection;
};

bool make_pair(LoopbackNetwork& network,
               const LoopbackConfig& config,
               u16 port,
               ConnectionPair& pair) {
    pair.left = network.create_transport(config);
    pair.right = network.create_transport(config);
    if (!pair.right->listen(port)) {
        return false;
    }
    pair.left_id = pair.left->connect(TransportAddress::loopback(port));
    if (pair.left_id == kInvalidConnection) {
        return false;
    }

    TransportEvent event;
    bool found = false;
    while (pair.right->receive(event)) {
        if (event.type == TransportEventType::Connected) {
            pair.right_id = event.connection;
            found = true;
        }
    }
    if (!found) {
        return false;
    }

    pair.left_connection = std::make_unique<NetConnection>(*pair.left, pair.left_id, 0);
    pair.right_connection = std::make_unique<NetConnection>(*pair.right, pair.right_id, 0);
    return true;
}

void pump(ConnectionPair& pair, u64 now_us) {
    pair.left->poll(now_us);
    pair.right->poll(now_us);

    TransportEvent event;
    while (pair.left->receive(event)) {
        pair.left_connection->handle_event(event, now_us);
    }
    while (pair.right->receive(event)) {
        pair.right_connection->handle_event(event, now_us);
    }

    pair.left_connection->poll(now_us);
    pair.right_connection->poll(now_us);
}

std::vector<u8> index_payload(u32 index) {
    BitWriter writer;
    writer.write_u32(index);
    return writer.take();
}

// Small enough to be reached well inside the initial congestion window and
// kReliableBacklogLimit, so the hold-back state is deterministic without
// needing an ack round trip mid-burst.
constexpr u32 kTestSendMargin = 8u;

} // namespace

TEST_CASE(net_reliable_ordered_under_loss) {
    LoopbackNetwork network(0xC0FFEEu);
    LoopbackConfig config;
    config.latency_ms = 20;
    config.jitter_ms = 10;
    config.loss_percent = 10;
    config.seed = 7;

    ConnectionPair pair;
    REQUIRE(make_pair(network, config, 7001, pair));

    constexpr u32 kMessageCount = 120;
    for (u32 index = 0; index < kMessageCount; ++index) {
        const std::vector<u8> payload = index_payload(index);
        REQUIRE(pair.left_connection->send_reliable(payload, 0));
    }

    std::vector<u32> received;
    for (u64 now = 0; now <= 20'000'000ull && received.size() < kMessageCount; now += 1000ull) {
        pump(pair, now);
        NetMessage message;
        while (pair.right_connection->receive(message)) {
            BitReader reader(std::span<const u8>(message.payload.data(), message.payload.size()));
            u32 index = 0;
            REQUIRE(reader.read_u32(index));
            received.push_back(index);
        }
    }

    if (received.size() != kMessageCount) {
        const NetConnectionStats& left_stats = pair.left_connection->stats();
        const NetConnectionStats& right_stats = pair.right_connection->stats();
        std::printf("    reliable received=%zu/%u left_pkts=%llu retrans=%llu cwnd=%u "
                    "rto=%.1f dropped=%llu right_pkts=%llu dup=%llu\n",
                    received.size(), kMessageCount,
                    static_cast<unsigned long long>(left_stats.packets_sent),
                    static_cast<unsigned long long>(left_stats.reliable_retransmits),
                    left_stats.congestion_window, left_stats.rto_ms,
                    static_cast<unsigned long long>(pair.left->stats().packets_dropped),
                    static_cast<unsigned long long>(right_stats.packets_received),
                    static_cast<unsigned long long>(right_stats.duplicate_packets));
    }
    REQUIRE(received.size() == kMessageCount);
    for (u32 index = 0; index < kMessageCount; ++index) {
        CHECK(received[index] == index);
    }

    const NetConnectionStats& stats = pair.left_connection->stats();
    CHECK(pair.left->stats().packets_dropped > 0);
    CHECK(stats.reliable_retransmits > 0);
    CHECK(stats.rtt_samples > 0);
    CHECK(stats.rtt_ms > 0.0);
    CHECK(stats.congestion_window >= kMinCongestionWindow);
    CHECK(stats.congestion_window <= kMaxCongestionWindow);
}

TEST_CASE(net_reliable_duplicate_suppression) {
    LoopbackNetwork network(1234u);
    LoopbackConfig config;
    config.latency_ms = 30;
    config.jitter_ms = 10;
    config.duplicate_percent = 60;
    config.seed = 11;

    ConnectionPair pair;
    REQUIRE(make_pair(network, config, 7002, pair));

    constexpr u32 kMessageCount = 40;
    for (u32 index = 0; index < kMessageCount; ++index) {
        const std::vector<u8> payload = index_payload(index);
        REQUIRE(pair.left_connection->send_reliable(payload, 0));
    }

    std::vector<u32> received;
    for (u64 now = 0; now <= 3'000'000ull; now += 1000ull) {
        pump(pair, now);
        NetMessage message;
        while (pair.right_connection->receive(message)) {
            BitReader reader(std::span<const u8>(message.payload.data(), message.payload.size()));
            u32 index = 0;
            REQUIRE(reader.read_u32(index));
            received.push_back(index);
        }
    }

    REQUIRE(received.size() == kMessageCount);
    for (u32 index = 0; index < kMessageCount; ++index) {
        CHECK(received[index] == index);
    }
    CHECK(pair.left->stats().packets_duplicated > 0);
    CHECK(pair.right_connection->stats().duplicate_packets > 0);
}

TEST_CASE(net_unreliable_sequenced_drops_stale) {
    LoopbackNetwork network(99u);
    LoopbackConfig config;
    config.latency_ms = 5;
    config.jitter_ms = 5;
    config.reorder_percent = 50;
    config.reorder_extra_ms = 50;
    config.seed = 3;

    ConnectionPair pair;
    REQUIRE(make_pair(network, config, 7003, pair));

    for (u32 index = 0; index < 20; ++index) {
        const std::vector<u8> payload = index_payload(index);
        REQUIRE(pair.left_connection->send_unreliable(payload, 0));
    }

    std::vector<u32> received;
    for (u64 now = 0; now <= 2'000'000ull; now += 1000ull) {
        pump(pair, now);
        NetMessage message;
        while (pair.right_connection->receive(message)) {
            BitReader reader(std::span<const u8>(message.payload.data(), message.payload.size()));
            u32 index = 0;
            REQUIRE(reader.read_u32(index));
            received.push_back(index);
        }
    }

    REQUIRE(!received.empty());
    CHECK(received.size() <= 20);
    for (usize index = 1; index < received.size(); ++index) {
        CHECK(received[index] > received[index - 1]);
    }
}

TEST_CASE(net_reliable_backlog_cap_and_window) {
    LoopbackNetwork network(42u);
    LoopbackConfig config;
    ConnectionPair pair;
    REQUIRE(make_pair(network, config, 7004, pair));

    u32 accepted = 0;
    for (u32 index = 0; index < 600; ++index) {
        const std::vector<u8> payload = index_payload(index);
        if (!pair.left_connection->send_reliable(payload, 0)) {
            break;
        }
        ++accepted;
    }

    CHECK(accepted == kReliableBacklogLimit);
    CHECK(pair.left->stats().packets_sent == kInitialCongestionWindow);
    CHECK(pair.left_connection->stats().reliable_backlog == kReliableBacklogLimit);
}

TEST_CASE(net_reliable_overflow_counts_dropped_enqueues) {
    LoopbackNetwork network(101u);
    LoopbackConfig config;
    ConnectionPair pair;
    REQUIRE(make_pair(network, config, 7101, pair));
    pair.left_connection->enable_reliable_overflow_diagnostics();

    for (u32 index = 0; index < kReliableBacklogLimit; ++index) {
        REQUIRE(pair.left_connection->send_reliable(index_payload(index), 0));
    }
    for (u32 index = 0; index < 5u; ++index) {
        CHECK(!pair.left_connection->send_reliable(index_payload(index), 0));
    }

    const NetReliableOverflowInfo* info = pair.left_connection->reliable_overflow_info();
    REQUIRE(info != nullptr);
    CHECK(info->dropped_enqueues == 5u);
    CHECK(info->backlog == kReliableBacklogLimit);
    CHECK(info->backlog_max == kReliableBacklogLimit);
    CHECK(pair.left_connection->stats().reliable_messages_sent == kReliableBacklogLimit);
}

TEST_CASE(net_reliable_overflow_observer_fires_once) {
    LoopbackNetwork network(102u);
    LoopbackConfig config;
    ConnectionPair pair;
    REQUIRE(make_pair(network, config, 7102, pair));

    int notifications = 0;
    u32 observed_dropped = 0u;
    pair.left_connection->enable_reliable_overflow_diagnostics(
        [&](NetConnectionId connection, const NetReliableOverflowInfo& info) {
            CHECK(connection == pair.left_id);
            ++notifications;
            observed_dropped = info.dropped_enqueues;
        });

    for (u32 index = 0; index < kReliableBacklogLimit; ++index) {
        REQUIRE(pair.left_connection->send_reliable(index_payload(index), 0));
    }
    CHECK(notifications == 0);
    CHECK(pair.left_connection->reliable_overflow_info() == nullptr);

    CHECK(!pair.left_connection->send_reliable(index_payload(999), 0));
    CHECK(notifications == 1);
    CHECK(observed_dropped == 1u);

    for (u32 index = 0; index < 4u; ++index) {
        CHECK(!pair.left_connection->send_reliable(index_payload(index), 0));
    }
    CHECK(notifications == 1);
    REQUIRE(pair.left_connection->reliable_overflow_info() != nullptr);
    CHECK(pair.left_connection->reliable_overflow_info()->dropped_enqueues == 5u);
}

TEST_CASE(net_reliable_overflow_episode_boundary) {
    LoopbackNetwork network(103u);
    LoopbackConfig config;
    ConnectionPair pair;
    REQUIRE(make_pair(network, config, 7103, pair));
    pair.left_connection->enable_reliable_overflow_diagnostics();

    for (u32 index = 0; index < kReliableBacklogLimit; ++index) {
        REQUIRE(pair.left_connection->send_reliable(index_payload(index), 0));
    }
    for (u32 index = 0; index < 5u; ++index) {
        CHECK(!pair.left_connection->send_reliable(index_payload(index), 0));
    }
    REQUIRE(pair.left_connection->reliable_overflow_info() != nullptr);
    CHECK(pair.left_connection->reliable_overflow_info()->dropped_enqueues == 5u);

    // Partial ack drain: the backlog shrinks but stays non-zero, so the
    // episode (and its count) must be preserved. An ack needs a round trip
    // (deliver, ack timer, ack delivery), so pump until it lands.
    u64 now_us = 0;
    u32 partial = kReliableBacklogLimit;
    for (u32 step = 0u; step < 16u && partial == kReliableBacklogLimit; ++step) {
        now_us += 10'000ull;
        pump(pair, now_us);
        partial = pair.left_connection->stats().reliable_backlog;
    }
    CHECK(partial > 0u && partial < kReliableBacklogLimit);
    REQUIRE(pair.left_connection->reliable_overflow_info() != nullptr);
    CHECK(pair.left_connection->reliable_overflow_info()->dropped_enqueues == 5u);

    // Refill to the cap and drop once more: still the same episode -> 6.
    for (u32 index = partial; index < kReliableBacklogLimit; ++index) {
        REQUIRE(pair.left_connection->send_reliable(index_payload(index), now_us));
    }
    CHECK(!pair.left_connection->send_reliable(index_payload(999), now_us));
    REQUIRE(pair.left_connection->reliable_overflow_info() != nullptr);
    CHECK(pair.left_connection->reliable_overflow_info()->dropped_enqueues == 6u);

    // A fresh tracker models the new-fill episode boundary without relying on
    // draining all 512 messages (which needs many congestion-window round trips
    // and is covered by the existing reliable-transport suites instead).
    pair.left_connection->enable_reliable_overflow_diagnostics();
    u32 partial2 = kReliableBacklogLimit;
    for (u32 step = 0u; step < 32u && partial2 == kReliableBacklogLimit; ++step) {
        now_us += 100'000ull;
        pump(pair, now_us);
        partial2 = pair.left_connection->stats().reliable_backlog;
    }
    REQUIRE(partial2 < kReliableBacklogLimit);
    REQUIRE(pair.left_connection->send_reliable(index_payload(1000), now_us));
    CHECK(pair.left_connection->reliable_overflow_info() == nullptr);

    for (u32 index = partial2 + 1u; index < kReliableBacklogLimit; ++index) {
        REQUIRE(pair.left_connection->send_reliable(index_payload(1000u + index), now_us));
    }
    CHECK(!pair.left_connection->send_reliable(index_payload(2000), now_us));
    REQUIRE(pair.left_connection->reliable_overflow_info() != nullptr);
    CHECK(pair.left_connection->reliable_overflow_info()->dropped_enqueues == 1u);
}

TEST_CASE(net_reliable_overflow_count_saturates) {
    LoopbackNetwork network(104u);
    LoopbackConfig config;
    ConnectionPair pair;
    REQUIRE(make_pair(network, config, 7104, pair));

    int notifications = 0;
    pair.left_connection->enable_reliable_overflow_diagnostics(
        [&](NetConnectionId, const NetReliableOverflowInfo&) { ++notifications; });

    // Seam: one real drop opens the episode, then a batch crosses UINT32_MAX
    // without billions of enqueues.
    pair.left_connection->record_reliable_enqueue_drops(1u, "first");
    REQUIRE(pair.left_connection->reliable_overflow_info() != nullptr);
    CHECK(pair.left_connection->reliable_overflow_info()->dropped_enqueues == 1u);
    CHECK(notifications == 1);

    pair.left_connection->record_reliable_enqueue_drops(
        static_cast<u64>(std::numeric_limits<u32>::max()) + 16u, "later");
    REQUIRE(pair.left_connection->reliable_overflow_info() != nullptr);
    CHECK(pair.left_connection->reliable_overflow_info()->dropped_enqueues ==
          std::numeric_limits<u32>::max());
    CHECK(pair.left_connection->reliable_overflow_info()->first_label == "first");
    CHECK(notifications == 1);
}

TEST_CASE(net_reliable_overflow_labeled_server_send) {
    LoopbackNetwork network(105u);
    LoopbackConfig config;

    auto server_transport = network.create_transport(config);
    NetServerConfig server_config;
    server_config.port = 7105; // NetServer::start() performs the listen itself.
    NetServer server(std::move(server_transport), server_config);
    REQUIRE(server.start());

    // Raw peers generate no handshake traffic, so both channel backlogs start
    // empty. Two connections verify per-connection isolation.
    auto peer_a = network.create_transport(config);
    REQUIRE(peer_a->connect(TransportAddress::loopback(7105)) != kInvalidConnection);
    server.poll(0);
    REQUIRE(server.peers().size() == 1u);
    const NetConnectionId id_a = server.peers().front().connection;

    auto peer_b = network.create_transport(config);
    REQUIRE(peer_b->connect(TransportAddress::loopback(7105)) != kInvalidConnection);
    server.poll(0);
    REQUIRE(server.peers().size() == 2u);
    const NetConnectionId id_b = server.peers().front().connection == id_a
                                     ? server.peers()[1].connection
                                     : server.peers().front().connection;

    NetConnection* channel = server.connection(id_a);
    REQUIRE(channel != nullptr);
    channel->enable_reliable_overflow_diagnostics();

    for (u32 index = 0; index < kReliableBacklogLimit; ++index) {
        REQUIRE(send_reliable(server, id_a, index_payload(index), 0, "Warmup"));
    }
    CHECK(!send_reliable(server, id_a, index_payload(999), 0, "RPC"));

    const NetReliableOverflowInfo* info = channel->reliable_overflow_info();
    REQUIRE(info != nullptr);
    CHECK(info->dropped_enqueues == 1u);
    CHECK(info->first_label == "RPC");
    CHECK(info->backlog == kReliableBacklogLimit);
    CHECK(info->backlog_max == kReliableBacklogLimit);

    const NetConnectionStats& stats = channel->stats();
    CHECK(info->backlog == stats.reliable_backlog);
    CHECK(info->unsent + info->unacked == stats.reliable_backlog);
    CHECK(info->window_full == (stats.reliable_inflight >= stats.congestion_window));

    const NetConnection* other = server.connection(id_b);
    REQUIRE(other != nullptr);
    CHECK(other->reliable_overflow_info() == nullptr);
}

TEST_CASE(net_reliable_overflow_opt_out_parity) {
    LoopbackNetwork network(106u);
    LoopbackConfig config;
    ConnectionPair off;
    REQUIRE(make_pair(network, config, 7106, off));
    ConnectionPair on;
    REQUIRE(make_pair(network, config, 7107, on));

    int notifications = 0;
    on.left_connection->enable_reliable_overflow_diagnostics(
        [&notifications](NetConnectionId, const NetReliableOverflowInfo&) { ++notifications; });

    for (u32 index = 0; index < kReliableBacklogLimit; ++index) {
        REQUIRE(off.left_connection->send_reliable(index_payload(index), 0));
        REQUIRE(on.left_connection->send_reliable(index_payload(index), 0));
    }
    for (u32 index = 0; index < 5u; ++index) {
        CHECK(!off.left_connection->send_reliable(index_payload(index), 0));
        CHECK(!on.left_connection->send_reliable(index_payload(index), 0));
    }

    CHECK(off.left_connection->reliable_overflow_diagnostics_enabled() == false);
    CHECK(off.left_connection->reliable_overflow_info() == nullptr);
    CHECK(notifications == 1);
    REQUIRE(on.left_connection->reliable_overflow_info() != nullptr);
    CHECK(on.left_connection->reliable_overflow_info()->dropped_enqueues == 5u);

    const NetConnectionStats& v1 = off.left_connection->stats();
    const NetConnectionStats& tracked = on.left_connection->stats();
    CHECK(v1.bytes_sent == tracked.bytes_sent);
    CHECK(v1.packets_sent == tracked.packets_sent);
    CHECK(v1.reliable_messages_sent == tracked.reliable_messages_sent);
    CHECK(v1.reliable_backlog == tracked.reliable_backlog);
    CHECK(v1.reliable_inflight == tracked.reliable_inflight);
    CHECK(v1.congestion_window == tracked.congestion_window);
    CHECK(v1.reliable_retransmits == tracked.reliable_retransmits);
    CHECK(off.left->stats().packets_sent == on.left->stats().packets_sent);

    // v1 baselines, independent of the tracker.
    CHECK(v1.packets_sent == kInitialCongestionWindow);
    CHECK(v1.reliable_messages_sent == kReliableBacklogLimit);
    CHECK(v1.reliable_backlog == kReliableBacklogLimit);
    CHECK(v1.reliable_retransmits == 0u);
}

// ---- opt-in packet-sequence send margin ----------------
// from a read-only look at the commit. No wire layout change:
// these cases only exercise the per-connection gate and its counters.

TEST_CASE(net_send_margin_default_zero_is_byte_identical) {
    LoopbackNetwork network_a(770u);
    LoopbackNetwork network_b(770u);
    LoopbackConfig config;
    config.seed = 13;

    ConnectionPair baseline;
    REQUIRE(make_pair(network_a, config, 7301, baseline));
    ConnectionPair configured;
    REQUIRE(make_pair(network_b, config, 7302, configured));
    // Explicitly configuring the default must change nothing.
    configured.left_connection->set_send_margin(0u);

    for (u64 tick = 0; tick < 200; ++tick) {
        const u64 now = tick * 1000ull;
        if (tick < 30) {
            REQUIRE(baseline.left_connection->send_reliable(index_payload(tick), now));
            REQUIRE(configured.left_connection->send_reliable(index_payload(tick), now));
        }
        if (tick % 3u == 0) {
            REQUIRE(baseline.left_connection->send_unreliable(index_payload(tick), now));
            REQUIRE(configured.left_connection->send_unreliable(index_payload(tick), now));
        }
        pump(baseline, now);
        pump(configured, now);
    }

    CHECK(baseline.left_connection->stats().packets_sent ==
          configured.left_connection->stats().packets_sent);
    CHECK(baseline.left_connection->stats().bytes_sent ==
          configured.left_connection->stats().bytes_sent);
    CHECK(baseline.left->stats().packets_sent == configured.left->stats().packets_sent);
    CHECK(configured.left_connection->send_margin_active() == false);
    CHECK(configured.left_connection->send_margin_reached() == false);
    CHECK(configured.left_connection->stats().suppressed_sends == 0u);
    CHECK(configured.left_connection->stats().send_margin_probes == 0u);
    CHECK(configured.left_connection->stats().send_margin_transitions == 0u);
}

TEST_CASE(net_send_margin_hold_back_refuses_data_sends) {
    LoopbackNetwork network(771u);
    LoopbackConfig config;
    ConnectionPair pair;
    REQUIRE(make_pair(network, config, 7303, pair));

    int entries = 0;
    int exits = 0;
    pair.left_connection->set_send_margin_observer(
        [&](NetConnectionId connection, bool is_entry) {
            CHECK(connection == pair.left_id);
            if (is_entry) {
                ++entries;
            } else {
                ++exits;
            }
        });
    pair.left_connection->set_send_margin(kTestSendMargin);
    CHECK(pair.left_connection->send_margin() == kTestSendMargin);
    CHECK(pair.left_connection->send_margin_active());
    CHECK(pair.left_connection->send_margin_sequence_length() == kAckHistoryBits);

    // No ack round trip: the outstanding reliable sequence span reaches the
    // margin exactly on the kTestSendMargin'th send.
    for (u32 index = 0; index < kTestSendMargin; ++index) {
        REQUIRE(pair.left_connection->send_reliable(index_payload(index), 0));
    }
    CHECK(pair.left_connection->send_margin_reached());
    CHECK(pair.left_connection->stats().send_margin_transitions == 1u);
    CHECK(entries == 1);
    CHECK(exits == 0);
    CHECK(pair.left_connection->send_byte_budget() == 0u);

    CHECK(!pair.left_connection->send_reliable(index_payload(999), 0));
    CHECK(!pair.left_connection->send_unreliable(index_payload(999), 0));
    CHECK(pair.left_connection->stats().suppressed_sends == 2u);
    // Still one entry, no exit: repeated refusals must not re-log the state.
    CHECK(pair.left_connection->stats().send_margin_transitions == 1u);
    CHECK(entries == 1);
    CHECK(exits == 0);
}

TEST_CASE(net_send_margin_ack_only_probe_interval) {
    LoopbackNetwork network(772u);
    LoopbackConfig config;
    ConnectionPair pair;
    REQUIRE(make_pair(network, config, 7304, pair));
    pair.left_connection->set_send_margin(kTestSendMargin);
    for (u32 index = 0; index < kTestSendMargin; ++index) {
        REQUIRE(pair.left_connection->send_reliable(index_payload(index), 0));
    }
    REQUIRE(pair.left_connection->send_margin_reached());

    // Never poll the transports: nothing is delivered, so no acks and no data
    // can flow. Only the connection's own liveness timer advances, and it was
    // armed at the exact entry instant (t = 0).
    const u64 packets_before = pair.left_connection->stats().packets_sent;
    pair.left_connection->poll(500'000);
    CHECK(pair.left_connection->stats().send_margin_probes == 0u);
    CHECK(pair.left_connection->stats().packets_sent == packets_before);

    pair.left_connection->poll(1'200'000);
    CHECK(pair.left_connection->stats().send_margin_probes == 1u);
    const u64 packets_after_first = pair.left_connection->stats().packets_sent;
    CHECK(packets_after_first == packets_before + 1u);

    pair.left_connection->poll(1'800'000);
    CHECK(pair.left_connection->stats().send_margin_probes == 1u);
    CHECK(pair.left_connection->stats().packets_sent == packets_after_first);
    CHECK(pair.left_connection->send_margin_reached());
    // Retransmits are data too: suppressed while held.
    CHECK(pair.left_connection->stats().reliable_retransmits == 0u);
}

TEST_CASE(net_send_margin_cumulative_ack_recovers) {
    LoopbackNetwork network(773u);
    LoopbackConfig config;
    ConnectionPair pair;
    REQUIRE(make_pair(network, config, 7305, pair));

    int entries = 0;
    int exits = 0;
    pair.left_connection->set_send_margin_observer(
        [&](NetConnectionId, bool is_entry) {
            if (is_entry) {
                ++entries;
            } else {
                ++exits;
            }
        });
    pair.left_connection->set_send_margin(kTestSendMargin);
    for (u32 index = 0; index < kTestSendMargin; ++index) {
        REQUIRE(pair.left_connection->send_reliable(index_payload(index), 0));
    }
    REQUIRE(pair.left_connection->send_margin_reached());
    REQUIRE(pair.left_connection->stats().send_margin_transitions == 1u);

    for (u64 now = 1'000; now <= 20'000 && pair.left_connection->send_margin_reached();
         now += 1'000) {
        pump(pair, now);
    }
    CHECK(!pair.left_connection->send_margin_reached());
    CHECK(pair.left_connection->stats().send_margin_transitions == 2u);
    CHECK(entries == 1);
    CHECK(exits == 1);
    CHECK(pair.left_connection->send_byte_budget() != 0u);
    CHECK(pair.left_connection->stats().suppressed_sends == 0u);

    // Data sends resume after the single cumulative-ack exit.
    REQUIRE(pair.left_connection->send_reliable(index_payload(77), 20'000));
    CHECK(pair.left_connection->send_margin_reached() == false);
    CHECK(pair.left_connection->stats().send_margin_transitions == 2u);
}

TEST_CASE(net_send_margin_bypass_when_disabled_or_internal_ack) {
    LoopbackNetwork network(774u);
    LoopbackConfig config;
    ConnectionPair baseline;
    REQUIRE(make_pair(network, config, 7306, baseline));
    ConnectionPair disabled;
    REQUIRE(make_pair(network, config, 7307, disabled));
    ConnectionPair internal;
    REQUIRE(make_pair(network, config, 7308, internal));

    disabled.left_connection->set_send_margin(kTestSendMargin);
    disabled.left_connection->set_send_margin_enabled(false);
    internal.left_connection->set_send_margin(kTestSendMargin);
    internal.left_connection->set_internal_ack_mode(true);

    CHECK(disabled.left_connection->send_margin_active() == false);
    CHECK(internal.left_connection->send_margin_active() == false);
    CHECK(internal.left_connection->send_margin() == kTestSendMargin);
    CHECK(internal.left_connection->send_margin_enabled());

    for (u32 index = 0; index < 40u; ++index) {
        REQUIRE(baseline.left_connection->send_reliable(index_payload(index), 0));
        REQUIRE(disabled.left_connection->send_reliable(index_payload(index), 0));
        REQUIRE(internal.left_connection->send_reliable(index_payload(index), 0));
    }

    const NetConnectionStats& expected = baseline.left_connection->stats();
    CHECK(expected.packets_sent == kInitialCongestionWindow);
    CHECK(disabled.left_connection->stats().packets_sent == expected.packets_sent);
    CHECK(internal.left_connection->stats().packets_sent == expected.packets_sent);
    CHECK(disabled.left_connection->stats().bytes_sent == expected.bytes_sent);
    CHECK(internal.left_connection->stats().bytes_sent == expected.bytes_sent);
    CHECK(disabled.left_connection->send_margin_reached() == false);
    CHECK(internal.left_connection->send_margin_reached() == false);
    CHECK(disabled.left_connection->stats().suppressed_sends == 0u);
    CHECK(internal.left_connection->stats().suppressed_sends == 0u);
    CHECK(disabled.left_connection->stats().send_margin_transitions == 0u);
    CHECK(internal.left_connection->stats().send_margin_transitions == 0u);
}

TEST_CASE(net_send_margin_wrap_safety_boundary) {
    CHECK(kSequenceNumberBits == 32u);
    CHECK(kSeqNumberHalf == 0x80000000u);
    CHECK(kSendMarginSequenceLength == kAckHistoryBits);

    CHECK(can_send_with_margin(kSendMarginSequenceLength, 0u));
    CHECK(can_send_with_margin(kSendMarginSequenceLength, kMaxSendMargin));
    CHECK(!can_send_with_margin(kSendMarginSequenceLength, kMaxSendMargin + 1u));
    CHECK(!can_send_with_margin(kSendMarginSequenceLength, kSeqNumberHalf));
    CHECK(!can_send_with_margin(kSendMarginSequenceLength,
                                std::numeric_limits<u32>::max()));

    // Exact predicate from the spec, in both directions.
    const u32 length = kSendMarginSequenceLength;
    CHECK(length + 1u + kMaxSendMargin < kSeqNumberHalf);
    CHECK(length + 1u + (kMaxSendMargin + 1u) >= kSeqNumberHalf);

    LoopbackNetwork network(775u);
    LoopbackConfig config;
    ConnectionPair pair;
    REQUIRE(make_pair(network, config, 7309, pair));

    // An unsafe request is clamped with a diagnostic rather than accepted.
    pair.left_connection->set_send_margin(kTestSendMargin);
    pair.left_connection->set_send_margin(kSeqNumberHalf);
    CHECK(pair.left_connection->send_margin() == kMaxSendMargin);
    CHECK(!pair.left_connection->send_margin_diagnostic().empty());
    CHECK(can_send_with_margin(pair.left_connection->send_margin_sequence_length(),
                               pair.left_connection->send_margin()));

    pair.left_connection->set_send_margin(kTestSendMargin);
    CHECK(pair.left_connection->send_margin() == kTestSendMargin);
    CHECK(pair.left_connection->send_margin_diagnostic().empty());
}
