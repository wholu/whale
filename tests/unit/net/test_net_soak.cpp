#include "whale/net/NetSoak.h"
#include "test_framework.h"

#include <cstdio>

using namespace whale;
using namespace whale::net;

namespace {

void print_report(const char* label, const SoakReport& report) {
    std::printf(
        "    [%s] players=%u ticks=%llu bw_peak=%.0f B/s rtt_p50=%.1f p99=%.1f loss=%.3f "
        "div_max=%.5f final=%.5f corrections=%llu orphans=%llu hits=%llu accepted=%.3f "
        "rewind_max=%.1fms rss_delta=%llu B ok=%d\n",
        label, report.player_count, static_cast<unsigned long long>(report.ticks),
        report.peak_bandwidth_bytes_per_second, report.p50_rtt_ms, report.p99_rtt_ms, report.measured_loss,
        report.max_divergence, report.final_divergence, static_cast<unsigned long long>(report.corrections),
        static_cast<unsigned long long>(report.orphan_entities),
        static_cast<unsigned long long>(report.hit_requests), report.hit_accept_ratio, report.max_rewind_ms,
        static_cast<unsigned long long>(
            report.rss_peak > report.rss_start ? report.rss_peak - report.rss_start : 0),
        report.ok ? 1 : 0);
}

} // namespace

TEST_CASE(test_net_soak_30_minutes_100ms_2pct) {
    SoakConfig config;
    config.player_count = 8;
    config.duration_seconds = 1800.0;
    config.profile = kNetSimProfiles[4]; // 50 ms each way -> ~100 ms RTT, 2 % loss
    config.seed = 0x51A7C0DEull;

    const SoakReport report = run_soak(config);
    print_report("soak-30m", report);

    CHECK(report.player_count == 8);
    CHECK(report.ticks == 108000);
    CHECK_NEAR(report.simulated_seconds, 1800.0, 1.0e-9);
    CHECK(report.profile == "soak-100ms-rtt-2");
    CHECK(report.clients.size() == 8);
    CHECK(report.samples.size() > 8 * 1700);

    // Bandwidth: M18 cap is 24 KB/s per client for the replicated stream. The
    // harness counts both directions, which is the stricter reading.
    CHECK(report.peak_bandwidth_bytes_per_second < 24.0 * 1024.0);
    CHECK(report.bandwidth_ok);
    CHECK(report.mean_bandwidth_bytes_per_second < 24.0 * 1024.0);

    // RTT/loss matrix.
    CHECK(report.p50_rtt_ms > 80.0);
    CHECK(report.p50_rtt_ms < 140.0);
    CHECK(report.p99_rtt_ms < 250.0);
    CHECK(report.measured_loss > 0.005);
    CHECK(report.measured_loss < 0.05);

    // Gate: 30 minutes with no divergence.
    CHECK(report.max_divergence < 0.02);
    CHECK(report.final_divergence < 0.001);
    CHECK(report.divergence_ok);
    CHECK(report.orphan_entities == 0);
    CHECK(report.entities_ok);
    CHECK(report.hit_requests > 1000);
    CHECK(report.hit_accept_ratio > 0.95);
    CHECK(report.shooter_hits == 0);
    CHECK(report.max_rewind_ms <= 250.5);
    CHECK(report.hitscan_ok);

    CHECK(report.reconnect_attempts == 1);
    CHECK(report.reconnect_successes == 1);
    CHECK(report.reconnect_clean);

    CHECK(report.history_bytes < 128 * 1024);
    CHECK(report.rss_flat);
    CHECK(report.ok);

    bool reconnected = false;
    for (const SoakClientReport& client : report.clients) {
        CHECK(client.commands_sent > 0);
        CHECK(client.commands_applied > 0);
        CHECK(client.snapshots_received > 0);
        CHECK(client.known_entities == 8 + 24);
        CHECK(client.max_divergence < 0.02);
        if (client.reconnected) {
            reconnected = true;
        }
    }
    CHECK(reconnected);
}

TEST_CASE(test_net_soak_four_players_short) {
    SoakConfig config;
    config.player_count = 4;
    config.duration_seconds = 60.0;
    config.profile = kNetSimProfiles[4];
    config.seed = 0x4F0A5EEDull;
    config.reconnect = false;
    config.drain_seconds = 4.0;

    const SoakReport report = run_soak(config);
    print_report("soak-4p-60s", report);

    CHECK(report.player_count == 4);
    CHECK(report.clients.size() == 4);
    CHECK(report.ticks == 3600u);
    CHECK(report.bandwidth_ok);
    CHECK(report.divergence_ok);
    CHECK(report.entities_ok);
    CHECK(report.hitscan_ok);
    CHECK(report.max_divergence < 0.02);
    CHECK(report.final_divergence < 0.001);
    CHECK(report.orphan_entities == 0u);
    CHECK(report.shooter_hits == 0u);
    CHECK(report.hit_requests > 100u);
    CHECK(report.ok);
    for (const SoakClientReport& client : report.clients) {
        CHECK(client.commands_sent > 0u);
        CHECK(client.commands_applied > 0u);
        CHECK(client.snapshots_received > 0u);
        CHECK(client.known_entities == 4u + 24u);
        CHECK(client.max_divergence < 0.02);
    }
}

TEST_CASE(test_net_soak_worst_matrix_short) {
    SoakConfig config;
    config.player_count = 8;
    config.duration_seconds = 120.0;
    config.profile = kNetSimProfiles[3]; // 300 ms each way, 10 % loss
    config.seed = 0xC0FFEEull;
    config.reconnect = false;
    config.command_resend_window = 64;
    config.command_budget_per_tick = 16;
    config.drain_seconds = 20.0;
    config.bandwidth_budget_bytes_per_second = 72.0 * 1024.0;

    const SoakReport report = run_soak(config);
    print_report("soak-worst-2m", report);

    CHECK(report.player_count == 8);
    // The worst profile is a functional matrix stress, not the 24 KB/s gate:
    // N1/N2 quantization and interest are unmerged, so the reference
    // replication path sends raw floats and needs a wider resend window to
    // cover a 600 ms command round trip.
    CHECK(report.peak_bandwidth_bytes_per_second < 72.0 * 1024.0);
    CHECK(report.max_divergence < 0.02);
    CHECK(report.final_divergence < 0.001);
    CHECK(report.orphan_entities == 0);
    CHECK(report.shooter_hits == 0);
    CHECK(report.max_rewind_ms <= 250.5);
    CHECK(report.measured_loss > 0.05);
    CHECK(report.reconnect_attempts == 0);
    CHECK(report.reconnect_clean);
    CHECK(report.hit_requests > 1000);
    CHECK(report.bandwidth_ok);
    CHECK(report.divergence_ok);
    CHECK(report.entities_ok);
    // 300 ms each way is 600 ms RTT: half-RTT already exceeds the 250 ms
    // rewind clamp, so the client sees an older pose than the server may
    // rewind to. Claims degrade by design; they must never hit the shooter.
    CHECK(!report.hitscan_ok);
    CHECK(report.hit_accept_ratio > 0.30);

    const std::string csv = soak_report_csv(report);
    CHECK(csv.find("time,player,bytes_sent") == 0);
    CHECK(csv.size() > 1024);
}

TEST_CASE(test_net_soak_240hz_covers_the_history_and_resend_windows) {
    // At 240 Hz the old fixed 60-tick history covers only 250 ms and the 16-tick
    // resend window only 67 ms. The constructor derives both from the configured
    // tick so a 100 ms-RTT profile still rewinds and accepts hits.
    SoakConfig config;
    config.player_count = 4;
    config.duration_seconds = 60.0;
    config.tick_seconds = 1.0 / 240.0;
    config.profile = kNetSimProfiles[4]; // 50 ms each way -> ~100 ms RTT
    config.seed = 0x240ull;
    config.reconnect = false;
    config.command_budget_per_tick = 16;

    const SoakReport report = run_soak(config);
    print_report("soak-240hz", report);

    CHECK(report.player_count == 4);
    CHECK(report.ticks > 10000);
    CHECK(report.hit_requests > 0);
    // The old history (60 ticks = 250 ms) would clamp the 150 ms rewind target
    // only near the oldest edge; the derived 85-tick history keeps it inside.
    CHECK(report.hit_accept_ratio > 0.80);
    CHECK(report.max_rewind_ms <= 250.5);
    CHECK(report.shooter_hits == 0);
    bool commands_applied = false;
    for (const SoakClientReport& client : report.clients) {
        CHECK(client.commands_sent > 0);
        commands_applied = commands_applied || client.commands_applied > 0;
    }
    CHECK(commands_applied);
}
