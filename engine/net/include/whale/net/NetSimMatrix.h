#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"

namespace whale::net {

// Deterministic CI network emulation. Latency and jitter are one-way values.
// The matrix mirrors M18 section 5; the soak profile is the 100 ms RTT / 2 %
// case used by the N3 gate (50 ms each way).
struct NetSimProfile {
    const char* name = "lan";
    f64 latency_ms = 5.0;
    f64 jitter_ms = 0.0;
    f64 loss = 0.0;                       // probability [0, 1]
    f64 duplication = 0.0;                // probability [0, 1]
    f64 reorder = 0.0;                    // probability [0, 1]; adds up to 30 ms extra delay
    f64 bandwidth_bytes_per_second = 0.0; // 0 = unlimited
};

inline constexpr NetSimProfile kNetSimProfiles[] = {
    {"lan-5ms-0", 5.0, 0.0, 0.0, 0.0, 0.0, 0.0},
    {"broadband-60ms-1", 60.0, 5.0, 0.01, 0.0, 0.0, 0.0},
    {"bad-150ms-5", 150.0, 15.0, 0.05, 0.01, 0.02, 0.0},
    {"worst-300ms-10", 300.0, 30.0, 0.10, 0.02, 0.05, 0.0},
    {"soak-100ms-rtt-2", 50.0, 5.0, 0.02, 0.0, 0.01, 0.0},
};

inline constexpr usize kNetSimProfileCount = sizeof(kNetSimProfiles) / sizeof(kNetSimProfiles[0]);

[[nodiscard]] const NetSimProfile* find_net_sim_profile(const char* name) noexcept;

enum class NetLane : u8 { Reliable = 0, UnreliableSequenced = 1 };

// SplitMix64: small, seedable, and identical on every platform we build.
class SplitMix64 {
public:
    explicit SplitMix64(u64 seed = 0x9E3779B97F4A7C15ull)
        : state_(seed == 0 ? 0x9E3779B97F4A7C15ull : seed) {}

    [[nodiscard]] u64 next() noexcept {
        u64 value = (state_ += 0x9E3779B97F4A7C15ull);
        value = (value ^ (value >> 30)) * 0xBF58476D1CE4E5B9ull;
        value = (value ^ (value >> 27)) * 0x94D049BB133111EBull;
        return value ^ (value >> 31);
    }

    // [0, 1)
    [[nodiscard]] f64 unit() noexcept { return static_cast<f64>(next() >> 11) * (1.0 / 9007199254740992.0); }

private:
    u64 state_ = 0x9E3779B97F4A7C15ull;
};

struct NetSimPacket {
    Array<u8> data;
    f64 delivery_time = 0.0;
    u64 sequence = 0;
    NetLane lane = NetLane::UnreliableSequenced;
    bool duplicate = false;
};

struct NetSimStats {
    u64 offered_packets = 0;
    u64 sent_copies = 0;
    u64 dropped_loss = 0;
    u64 dropped_bandwidth = 0;
    u64 dropped_oversize = 0;
    u64 dropped_queue_full = 0;
    u64 duplicated = 0;
    u64 reordered = 0;
    u64 bytes_offered = 0;
    u64 bytes_sent = 0;
    u64 received_packets = 0;
    u64 received_bytes = 0;
    u64 duplicate_deliveries = 0;
    u64 out_of_order_deliveries = 0;

    [[nodiscard]] f64 loss_rate() const noexcept {
        return offered_packets == 0 ? 0.0
                                    : static_cast<f64>(dropped_loss + dropped_bandwidth + dropped_oversize +
                                                       dropped_queue_full) /
                                          static_cast<f64>(offered_packets);
    }
};

// One direction of a virtual link. Packets are copied into a delayed queue and
// released by `receive` when the supplied virtual clock reaches their
// delivery time. No threads, sleeps, or wall-clock reads.
class NetSimChannel {
public:
    static constexpr usize kMaxPayload = 1200;

    NetSimChannel() = default;
    NetSimChannel(const NetSimProfile& profile, u64 seed);

    void reset(const NetSimProfile& profile, u64 seed);

    // Returns false when the packet was dropped (loss, bandwidth, or size).
    // `sequence_out` reports the assigned sequence on success.
    [[nodiscard]] bool send(f64 now, const u8* data, usize size, NetLane lane, u64* sequence_out = nullptr);
    [[nodiscard]] bool receive(f64 now, NetSimPacket& out);

    [[nodiscard]] const NetSimProfile& profile() const noexcept { return profile_; }
    [[nodiscard]] const NetSimStats& stats() const noexcept { return stats_; }
    [[nodiscard]] usize pending() const noexcept { return queue_.size(); }
    void clear();

private:
    struct Delayed {
        Array<u8> data;
        f64 delivery_time = 0.0;
        u64 sequence = 0;
        NetLane lane = NetLane::UnreliableSequenced;
        bool duplicate = false;
    };

    void refill_tokens(f64 now) noexcept;

    NetSimProfile profile_{};
    SplitMix64 random_{};
    Array<Delayed> queue_;
    NetSimStats stats_{};
    u64 next_sequence_ = 0;
    u64 last_delivered_sequence_ = 0;
    f64 tokens_ = 0.0;
    f64 last_refill_time_ = 0.0;
    bool has_refill_time_ = false;
};

} // namespace whale::net
