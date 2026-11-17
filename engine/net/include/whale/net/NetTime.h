#pragma once

#include "whale/core/Config.h"
#include "whale/physics/PhysicsTypes.h"

#include <array>
#include <cmath>
#include <vector>

namespace whale::net {

// Offset estimator for server-authoritative time. Each sample is paired with
// the round-trip estimate from the connection; the lowest-RTT sample in a
// short window wins (the NTP argument), so a delayed packet cannot drag the
// clock backwards. Samples older than the window are discarded.
class NetClockEstimator {
public:
    explicit NetClockEstimator(u64 window_us = 5'000'000ull, usize capacity = 32);

    // `server_time_us` is the timestamp carried by the authoritative message;
    // `client_recv_us` is the local receive time; `rtt_us` is the connection's
    // current smoothed RTT estimate (0 if unknown).
    void sample(u64 server_time_us, u64 client_recv_us, u64 rtt_us);
    void reset();

    // Estimated server time at a local instant.
    [[nodiscard]] u64 estimate_server_time(u64 client_now_us) const;
    [[nodiscard]] u64 estimated_server_time_at(u64 client_now_us) const {
        return estimate_server_time(client_now_us);
    }

    [[nodiscard]] u64 offset_us() const noexcept { return offset_us_; }
    [[nodiscard]] u64 best_rtt_us() const noexcept { return best_rtt_us_; }
    [[nodiscard]] u64 samples() const noexcept { return accepted_samples_; }
    [[nodiscard]] bool valid() const noexcept { return have_sample_; }

private:
    struct Sample {
        u64 client_recv_us = 0;
        u64 offset_us = 0;
        u64 rtt_us = 0;
    };

    void prune(u64 now_us);

    u64 window_us_ = 5'000'000ull;
    std::vector<Sample> samples_{};
    usize capacity_ = 32;
    u64 offset_us_ = 0;
    u64 best_rtt_us_ = 0;
    u64 accepted_samples_ = 0;
    bool have_sample_ = false;
};

// ---------------------------------------------------------------------------
// Live NetSoak clock guard
//

// Whale has no unresolved-handle cache and no absolute platform-time base, so
// the literal Iris hot/cold handle cache is NOT faked. The Whale analogue of a
// stuck clock is NetSoak's sticky minimum-RTT latch: `best_rtt` only ever moves
// down and `clock_offset` is refreshed only from a sample beating that
// historical minimum. With echo silence the RTT window is never pruned while
// `estimated_server_time` keeps advancing from a frozen offset. This guard
// re-bases the live soak clock from a process-relative unsigned elapsed,
// refuses out-of-window / epoch-mismatched pairings, and derives the offset
// only from a SAME-PACKET (rtt, server_time) pair. The gate is process-wide
// and default OFF; with it off NetSoak::update_clock is byte-identical.
// ---------------------------------------------------------------------------

struct NetSoakClockStats {
    u64 stale_refusals = 0;   // out-of-window samples pruned or refused
    u64 epoch_mismatches = 0; // server-time epoch jumps detected
    u64 rebases = 0;          // corrective re-bases (enable / silence / epoch)
    u64 wrap_events = 0;      // 32-bit ms clock wrap crossings
    u64 wrap_refusals = 0;    // refusals coincident with a wrap (expect 0)
    u64 invalid_refusals = 0; // negative/future echo or rtt > 1 s
    u64 accepted_samples = 0; // same-packet pairs accepted
    u64 guard_updates = 0;    // guarded update_clock invocations
};

inline NetSoakClockStats& net_soak_clock_stats() noexcept {
    static NetSoakClockStats stats{};
    return stats;
}

inline void reset_net_soak_clock_stats() noexcept { net_soak_clock_stats() = NetSoakClockStats{}; }

inline bool& net_soak_clock_guard_enabled() noexcept {
    static bool enabled = false;
    return enabled;
}

inline u64& net_soak_clock_guard_epoch() noexcept {
    static u64 epoch = 0;
    return epoch;
}

inline void set_net_soak_clock_guard_enabled(bool value) noexcept {
    bool& enabled = net_soak_clock_guard_enabled();
    if (value && !enabled) {
        ++net_soak_clock_guard_epoch(); // enable is a new estimator epoch
    }
    enabled = value;
}

// Header-only guard state: NetTime.cpp is not part of this port. All elapsed
// time is accumulated in u64; the only narrowing is the deliberate emulation
// of a 32-bit ms timestamp, whose wrap is extended (never treated as elapsed).
class NetSoakClockGuard {
public:
    static constexpr u64 kWindowMs = 5'000ull;
    static constexpr u64 kSilenceRebaseMs = 5'000ull;
    static constexpr f64 kMaxRttMs = 1'000.0;
    static constexpr f64 kEpochJumpMs = 750.0;
    static constexpr u64 kU32Wrap = 1ull << 32;

    void reset() {
        window_.clear();
        last_raw_ms_ = 0;
        extended_ms_ = 0;
        epoch_ = 0;
        last_echo_ms_ = 0;
        rebase_server_ms_ = 0.0;
        offset_ms_ = 0.0;
        best_rtt_ms_ = 0.0;
        have_base_ = false;
        have_offset_ = false;
    }

    // Re-anchor the process-relative clock without discarding the current
    // offset: the next same-packet sample is responsible for correcting it.
    void rebase(u64 now_ms, f64 server_time_ms, u64 epoch) {
        window_.clear();
        const u32 raw = static_cast<u32>(now_ms);
        last_raw_ms_ = raw;
        extended_ms_ = now_ms;
        epoch_ = epoch;
        last_echo_ms_ = now_ms;
        rebase_server_ms_ = server_time_ms;
        have_base_ = true;
        ++net_soak_clock_stats().rebases;
    }

    // Advance the wrap-extended clock and prune the RTT window even when no
    // echo arrives. Returns true when a 32-bit ms wrap was crossed.
    bool advance(u64 now_ms) {
        const u32 raw = static_cast<u32>(now_ms);
        bool wrapped = false;
        if (!have_base_) {
            last_raw_ms_ = raw;
            extended_ms_ = now_ms;
            last_echo_ms_ = now_ms;
            have_base_ = true;
        } else {
            if (raw < last_raw_ms_) {
                ++net_soak_clock_stats().wrap_events;
                wrapped = true;
                extended_ms_ += (kU32Wrap - static_cast<u64>(last_raw_ms_)) + static_cast<u64>(raw);
            } else {
                extended_ms_ += static_cast<u64>(raw) - static_cast<u64>(last_raw_ms_);
            }
            last_raw_ms_ = raw;
        }
        prune();
        return wrapped;
    }

    // Feed one (now, server_time, echo_time) triple. Returns true when a
    // fresh same-packet pair updated the offset.
    bool update(u64 now_ms, f64 server_time_ms, f64 echo_time_ms, u64 epoch) {
        NetSoakClockStats& stats = net_soak_clock_stats();
        ++stats.guard_updates;
        const bool wrapped = advance(now_ms);

        if (!have_base_ || epoch != epoch_) {
            rebase(now_ms, server_time_ms, epoch); // re-base on enable / first use
        }

        // Negative/future echoes and implausible RTTs are refused with the
        // offset left exactly as it was.
        if (!(echo_time_ms > 0.0) || echo_time_ms > static_cast<f64>(now_ms)) {
            ++stats.invalid_refusals;
            if (wrapped) {
                ++stats.wrap_refusals;
            }
            return false;
        }
        const f64 rtt = static_cast<f64>(now_ms) - echo_time_ms;
        if (!(rtt >= 0.0 && rtt <= kMaxRttMs)) {
            ++stats.invalid_refusals;
            if (wrapped) {
                ++stats.wrap_refusals;
            }
            return false;
        }

        const bool silence = have_offset_ && extended_ms_ > last_echo_ms_ &&
                             extended_ms_ - last_echo_ms_ > kSilenceRebaseMs;
        const bool epoch_jump = have_offset_ && std::fabs(server_time_ms - (extended_ms_ + offset_ms_)) >
                                                    kEpochJumpMs;
        if (silence || epoch_jump) {
            if (epoch_jump) {
                ++stats.epoch_mismatches;
                // The whole window belongs to the old epoch: refuse it in one
                // episode rather than pairing its old RTT with a new time.
                ++stats.stale_refusals;
            }
            rebase(now_ms, server_time_ms, epoch);
        }

        // The offset comes ONLY from this packet's rtt and server_time. A
        // windowed RTT is never re-paired with a newer server_time.
        Sample sample;
        sample.elapsed_ms = extended_ms_;
        sample.epoch = epoch_;
        sample.rtt_ms = rtt;
        sample.offset_ms = server_time_ms - (static_cast<f64>(extended_ms_) - rtt * 0.5);
        window_.push_back(sample);

        const Sample* best = nullptr;
        for (const Sample& candidate : window_) {
            if (candidate.epoch != epoch_) {
                continue; // no stale-extremum pinning across a re-base
            }
            if (best == nullptr || candidate.rtt_ms <= best->rtt_ms) {
                best = &candidate; // ties prefer the newest sample
            }
        }
        if (best == nullptr) {
            ++stats.stale_refusals;
            if (wrapped) {
                ++stats.wrap_refusals;
            }
            return false;
        }
        offset_ms_ = best->offset_ms;
        best_rtt_ms_ = best->rtt_ms;
        have_offset_ = true;
        last_echo_ms_ = extended_ms_;
        ++stats.accepted_samples;
        return true;
    }

    [[nodiscard]] f64 offset_ms() const noexcept { return offset_ms_; }
    [[nodiscard]] f64 estimated_server_ms() const noexcept { return extended_ms_ + offset_ms_; }
    [[nodiscard]] f64 best_rtt_ms() const noexcept { return best_rtt_ms_; }
    [[nodiscard]] f64 server_ref_ms() const noexcept { return rebase_server_ms_; }
    [[nodiscard]] u64 extended_ms() const noexcept { return extended_ms_; }
    [[nodiscard]] u64 epoch() const noexcept { return epoch_; }
    [[nodiscard]] usize window_size() const noexcept { return window_.size(); }

private:
    struct Sample {
        u64 elapsed_ms = 0;
        u64 epoch = 0;
        f64 rtt_ms = 0.0;
        f64 offset_ms = 0.0;
    };

    void prune() {
        while (!window_.empty() && extended_ms_ > window_.front().elapsed_ms &&
               extended_ms_ - window_.front().elapsed_ms > kWindowMs) {
            window_.erase(window_.begin());
            ++net_soak_clock_stats().stale_refusals;
        }
    }

    std::vector<Sample> window_{};
    u64 last_raw_ms_ = 0;
    u64 extended_ms_ = 0;
    u64 epoch_ = 0;
    u64 last_echo_ms_ = 0;
    f64 rebase_server_ms_ = 0.0;
    f64 offset_ms_ = 0.0;
    f64 best_rtt_ms_ = 0.0;
    bool have_base_ = false;
    bool have_offset_ = false;
};

// Buffers authoritative states and samples them at a delayed playback time.
// Two snapshots bracket the requested time; position lerps and rotation
// slerps. Requests outside the buffer clamp to the newest state rather than
// extrapolating into divergent motion.
class NetInterpolator {
public:
    explicit NetInterpolator(usize capacity = 8);

    void reset();

    // Timestamps are server microseconds. Out-of-order and duplicate times are
    // ignored; older entries beyond the capacity are dropped.
    bool push(u64 server_time_us, const physics::CharacterState& state);

    [[nodiscard]] bool sample(u64 playback_time_us, physics::CharacterState& out) const;

    [[nodiscard]] usize size() const noexcept { return count_; }
    [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
    [[nodiscard]] u64 newest_time_us() const;
    [[nodiscard]] u64 oldest_time_us() const;

private:
    struct Entry {
        u64 time_us = 0;
        physics::CharacterState state{};
    };

    // Deque-free ring: `head_` is the oldest entry.
    std::vector<Entry> entries_{};
    usize capacity_ = 8;
    usize head_ = 0;
    usize count_ = 0;
};

} // namespace whale::net
