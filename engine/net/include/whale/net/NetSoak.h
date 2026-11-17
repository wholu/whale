#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/net/NetLagCompensation.h"
#include "whale/net/NetSimMatrix.h"

#include <string>

namespace whale::net {

struct SoakConfig {
    u32 player_count = 8;
    f64 duration_seconds = 1800.0; // 30 minutes of virtual time
    f64 tick_seconds = 1.0 / 60.0;
    u32 snapshot_interval_ticks = 2; // 30 Hz
    NetSimProfile profile = kNetSimProfiles[4];
    u64 seed = 0x5EED1234ull;

    f64 bandwidth_budget_bytes_per_second = 24.0 * 1024.0;
    f64 divergence_snap_meters = 0.02;
    f64 convergence_tolerance_meters = 0.001;
    f64 max_rss_growth_bytes = 32.0 * 1024.0 * 1024.0;

    // Number of oldest unacked commands resent each tick and how many the
    // server may apply per tick. The window must cover the command RTT or the
    // server starves; the default covers 100 ms RTT.
    u32 command_resend_window = 16;
    u32 command_budget_per_tick = 16;

    f64 hitscan_interval_seconds = 0.5;
    f64 spawn_interval_seconds = 3.0;
    u32 max_props = 24;

    bool reconnect = true;
    f64 reconnect_at_seconds = 900.0;
    f64 reconnect_downtime_seconds = 3.0;
    f64 drain_seconds = 4.0;

    bool record_samples = true;
    u32 history_ticks = 60;
    f64 interpolation_delay_seconds = 0.100;
    f64 max_rewind_seconds = 0.250;
};

// One row per client per simulated second. `bytes_sent` is client -> server,
// `bytes_received` is server -> client.
struct SoakSample {
    f64 time = 0.0;
    PlayerId player = kInvalidPlayer;
    f64 bytes_sent = 0.0;
    f64 bytes_received = 0.0;
    f64 rtt_ms = 0.0;
    f64 loss = 0.0;
    u64 corrections = 0;
    u32 known_entities = 0;
    u64 rss_bytes = 0;
};

struct SoakClientReport {
    PlayerId player = kInvalidPlayer;
    f64 bytes_sent = 0.0;
    f64 bytes_received = 0.0;
    f64 peak_bytes_per_second = 0.0;
    f64 p50_rtt_ms = 0.0;
    f64 p99_rtt_ms = 0.0;
    u64 commands_sent = 0;
    u64 commands_applied = 0;
    u64 snapshots_received = 0;
    u64 corrections = 0;
    u64 shots_fired = 0;
    u64 claims_accepted = 0;
    u64 claims_rejected = 0;
    u64 events_received = 0;
    u32 known_entities = 0;
    f64 max_divergence = 0.0;
    bool reconnected = false;
};

struct SoakReport {
    bool ok = false;
    u32 player_count = 0;
    f64 simulated_seconds = 0.0;
    u64 ticks = 0;
    std::string profile;
    u64 seed = 0;

    f64 peak_bandwidth_bytes_per_second = 0.0;
    f64 mean_bandwidth_bytes_per_second = 0.0;
    f64 p50_rtt_ms = 0.0;
    f64 p95_rtt_ms = 0.0;
    f64 p99_rtt_ms = 0.0;
    f64 measured_loss = 0.0;

    f64 max_divergence = 0.0;
    f64 final_divergence = 0.0;
    u64 corrections = 0;
    u64 orphan_entities = 0;
    u64 spawns = 0;
    u64 despawns = 0;

    u64 hit_requests = 0;
    u64 hit_accepted = 0;
    u64 hit_rejected = 0;
    u64 hit_clamps = 0;
    u64 shooter_hits = 0;
    f64 max_rewind_ms = 0.0;
    f64 hit_accept_ratio = 0.0;

    u64 reconnect_attempts = 0;
    u64 reconnect_successes = 0;
    bool reconnect_clean = false;

    u64 rss_start = 0;
    u64 rss_peak = 0;
    u64 rss_end = 0;
    bool rss_flat = false;
    u64 history_bytes = 0;

    Array<SoakClientReport> clients;
    Array<SoakSample> samples;

    bool bandwidth_ok = false;
    bool divergence_ok = false;
    bool entities_ok = false;
    bool hitscan_ok = false;
};

// Runs one deterministic headless server and `player_count` fake clients over a
// virtual clock. The reference movement/snapshot path here is deliberately
// small; it stands in for N1/N2 until those lanes land. The soak only depends
// on the `IRewindHistory` and `NetSimChannel` contracts.
[[nodiscard]] SoakReport run_soak(const SoakConfig& config);

[[nodiscard]] std::string soak_report_csv(const SoakReport& report);

} // namespace whale::net
