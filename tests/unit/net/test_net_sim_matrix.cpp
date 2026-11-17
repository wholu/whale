#include "whale/net/NetSimMatrix.h"
#include "test_framework.h"

#include <cmath>

using namespace whale;
using namespace whale::net;

namespace {

NetSimProfile custom_profile(f64 latency_ms, f64 jitter_ms, f64 loss, f64 duplication, f64 reorder,
                             f64 bandwidth) {
    NetSimProfile profile;
    profile.name = "custom";
    profile.latency_ms = latency_ms;
    profile.jitter_ms = jitter_ms;
    profile.loss = loss;
    profile.duplication = duplication;
    profile.reorder = reorder;
    profile.bandwidth_bytes_per_second = bandwidth;
    return profile;
}

usize drain_packets(NetSimChannel& channel, f64 now) {
    usize count = 0;
    NetSimPacket packet;
    while (channel.receive(now, packet)) {
        ++count;
    }
    return count;
}

} // namespace

TEST_CASE(test_netsim_matrix_profiles) {
    CHECK(kNetSimProfileCount == 5);
    const NetSimProfile* lan = find_net_sim_profile("lan-5ms-0");
    REQUIRE(lan != nullptr);
    CHECK_NEAR(lan->latency_ms, 5.0, 1.0e-9);
    CHECK_NEAR(lan->loss, 0.0, 1.0e-9);

    const NetSimProfile* worst = find_net_sim_profile("worst-300ms-10");
    REQUIRE(worst != nullptr);
    CHECK_NEAR(worst->latency_ms, 300.0, 1.0e-9);
    CHECK_NEAR(worst->loss, 0.10, 1.0e-9);

    const NetSimProfile* soak = find_net_sim_profile("soak-100ms-rtt-2");
    REQUIRE(soak != nullptr);
    CHECK_NEAR(soak->latency_ms, 50.0, 1.0e-9);
    CHECK_NEAR(soak->loss, 0.02, 1.0e-9);
    CHECK(find_net_sim_profile("missing") == nullptr);
}

TEST_CASE(test_netsim_latency_and_loss) {
    NetSimChannel channel(custom_profile(5.0, 0.0, 0.0, 0.0, 0.0, 0.0), 1);
    const u8 payload[4] = {1, 2, 3, 4};
    CHECK(channel.send(0.0, payload, sizeof(payload), NetLane::UnreliableSequenced));
    NetSimPacket packet;
    CHECK(!channel.receive(0.004, packet));
    CHECK(channel.receive(0.005, packet));
    CHECK(packet.data.size() == sizeof(payload));
    CHECK(packet.data[2] == 3);
    CHECK(!channel.receive(0.005, packet));
    CHECK(channel.stats().received_packets == 1);
    CHECK(channel.stats().sent_copies == 1);
}

TEST_CASE(test_netsim_loss_is_seeded_and_approximate) {
    const NetSimProfile profile = custom_profile(0.0, 0.0, 0.25, 0.0, 0.0, 0.0);
    NetSimChannel channel(profile, 12345);
    const u8 payload[8] = {};
    const usize attempts = 4000;
    for (usize index = 0; index < attempts; ++index) {
        (void)channel.send(0.0, payload, sizeof(payload), NetLane::UnreliableSequenced);
    }
    const usize received = drain_packets(channel, 1.0);
    const f64 measured = static_cast<f64>(received) / static_cast<f64>(attempts);
    CHECK_NEAR(measured, 0.75, 0.03);
    CHECK_NEAR(channel.stats().loss_rate(), 0.25, 0.03);

    NetSimChannel replay(profile, 12345);
    for (usize index = 0; index < attempts; ++index) {
        (void)replay.send(0.0, payload, sizeof(payload), NetLane::UnreliableSequenced);
    }
    CHECK(drain_packets(replay, 1.0) == received);
    CHECK(replay.stats().dropped_loss == channel.stats().dropped_loss);
}

TEST_CASE(test_netsim_duplication_and_reorder) {
    NetSimChannel duplicate(custom_profile(1.0, 0.0, 0.0, 1.0, 0.0, 0.0), 7);
    const u8 payload[2] = {9, 8};
    CHECK(duplicate.send(0.0, payload, sizeof(payload), NetLane::Reliable));
    CHECK(duplicate.stats().duplicated == 1);
    CHECK(duplicate.stats().sent_copies == 2);
    const usize deliveries = drain_packets(duplicate, 10.0);
    CHECK(deliveries == 2);
    CHECK(duplicate.stats().duplicate_deliveries == 1);

    // Reorder adds delay but never loses a packet.
    NetSimChannel reorder(custom_profile(10.0, 0.0, 0.0, 0.0, 1.0, 0.0), 9);
    for (usize index = 0; index < 64; ++index) {
        CHECK(reorder.send(0.0, payload, sizeof(payload), NetLane::UnreliableSequenced));
    }
    CHECK(reorder.stats().reordered > 0);
    CHECK(drain_packets(reorder, 10.0) == 64);
}

TEST_CASE(test_netsim_bandwidth_bucket) {
    NetSimChannel channel(custom_profile(0.0, 0.0, 0.0, 0.0, 0.0, 1000.0), 3);
    u8 payload[100] = {};
    usize accepted = 0;
    for (usize index = 0; index < 64; ++index) {
        if (channel.send(0.0, payload, sizeof(payload), NetLane::UnreliableSequenced)) {
            ++accepted;
        }
    }
    // 1200 B initial burst / 100 B packets = 12 packets, then the bucket is dry.
    CHECK(accepted >= 10);
    CHECK(accepted <= 13);
    CHECK(channel.stats().dropped_bandwidth > 0);

    const usize before = accepted;
    for (usize index = 0; index < 20; ++index) {
        if (channel.send(1.0, payload, sizeof(payload), NetLane::UnreliableSequenced)) {
            ++accepted;
        }
    }
    CHECK(accepted - before >= 8);
    CHECK(accepted - before <= 12);
}

TEST_CASE(test_netsim_oversize_and_invalid) {
    NetSimChannel channel(custom_profile(0.0, 0.0, 0.0, 0.0, 0.0, 0.0), 4);
    Array<u8> huge;
    huge.resize(NetSimChannel::kMaxPayload + 1);
    CHECK(!channel.send(0.0, huge.data(), huge.size(), NetLane::Reliable));
    CHECK(channel.stats().dropped_oversize == 1);
    CHECK(!channel.send(0.0, nullptr, 4, NetLane::Reliable));
    CHECK(!channel.send(std::nan(""), huge.data(), 1, NetLane::Reliable));
}
