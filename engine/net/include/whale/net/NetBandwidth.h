#pragma once

#include "whale/core/Config.h"
#include "whale/net/NetConfig.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace whale::net {

// M18 target: 24 KB/s per client at 30 snapshots/s, i.e. 800 wire bytes per
// snapshot including the packet header. A fixed per-tick budget also bounds any
// one-second window, which a token bucket starting full would not.
struct BandwidthSettings {
    // 0 means unlimited. That is the N0-compatible default; a session opts in
    // to the M18 24 KB/s target with set_bandwidth_budget().
    u32 bytes_per_second = 0;
    u32 snapshot_hz = kSnapshotHz;
    u32 max_snapshot_payload = static_cast<u32>(kDefaultSnapshotPayload);

    // ---- distribution-state proportion port ---------------------------

    // be split between gameplay and idle-gameplay distribution states. These
    // settings are additive: with the defaults below (gameplay = 1.0, idle =
    // -1), every existing caller keeps its exact legacy bandwidth.
    f64 gameplay_proportion = 1.0;
    // Negative is the legacy/off sentinel: the idle override is ignored until
    // a caller supplies a finite value >= 0.
    f64 idle_proportion = -1.0;

    // Non-finite values fall back to the legacy default; finite values are
    // clamped to [0, 1]. `fallback` is 1.0 for the gameplay proportion and -1.0
    // for the idle sentinel (the sentinel is tested before normalization).
    static f64 normalized_proportion(f64 value, f64 fallback) noexcept {
        const f64 resolved = std::isfinite(value) ? value : fallback;
        return std::min(1.0, std::max(0.0, resolved));
    }

    // The idle override is live only for a finite, non-negative value. A NaN
    // fails the >= 0 test as well; the explicit isfinite also rejects infinities.
    [[nodiscard]] bool idle_proportion_usable() const noexcept {
        return std::isfinite(idle_proportion) && idle_proportion >= 0.0;
    }

    // Active proportion for the caller's distribution state. IdleGameplay uses
    // the idle value only when it is usable; otherwise the gameplay proportion
    // applies. Both are clamped to [0, 1] by normalized_proportion().
    [[nodiscard]] f64 active_proportion(bool idle_gameplay) const noexcept {
        if (idle_gameplay && idle_proportion_usable()) {
            return normalized_proportion(idle_proportion, 1.0);
        }
        return normalized_proportion(gameplay_proportion, 1.0);
    }

    // The incoming cap for a state: nominal bandwidth scaled by the active
    // proportion. A nominal zero remains the unlimited sentinel (unchanged
    // legacy semantics); a non-zero nominal scaled to zero stays zero.
    [[nodiscard]] u32 cap_for(bool idle_gameplay) const noexcept {
        if (bytes_per_second == 0u) {
            return 0u; // unlimited
        }
        const f64 scaled = static_cast<f64>(bytes_per_second) * active_proportion(idle_gameplay);
        if (scaled <= 0.0) {
            return 0u;
        }
        // bytes_per_second is u32, so the scaled value cannot exceed max u32
        // unless a future caller widens the field; guard anyway.
        if (scaled >= static_cast<f64>(0xFFFFFFFFu)) {
            return 0xFFFFFFFFu;
        }
        return static_cast<u32>(scaled);
    }

    [[nodiscard]] u32 bytes_per_tick() const {
        if (bytes_per_second == 0u) {
            return 0u; // unlimited
        }
        const u32 hz = snapshot_hz == 0u ? kSnapshotHz : snapshot_hz;
        const u32 budget = bytes_per_second / hz;
        return budget == 0u ? 1u : budget;
    }
};

// Per-client per-tick accounting. begin_tick resets the tick counter; consume
// refuses a record set that would cross the limit, and the caller defers those
// records to the next tick (age priority then lifts them).
class BandwidthBudget {
public:
    explicit BandwidthBudget(BandwidthSettings settings = {}) : settings_(settings) {}

    void configure(BandwidthSettings settings) {
        settings_ = settings;
        used_.clear();
        total_.clear();
        // A configure is a reset: every client's transition state starts fresh
        // (was_enforcing = false, force_callback = true) so the new allotment is
        // pushed even if the numbers did not change.
        enforcement_.clear();
    }

    void begin_tick(u32 client_id) {
        used_[client_id] = 0u;
    }

    [[nodiscard]] bool unlimited() const noexcept { return settings_.bytes_per_second == 0u; }
    [[nodiscard]] u32 limit() const noexcept { return settings_.bytes_per_tick(); }
    [[nodiscard]] u32 max_payload() const noexcept { return settings_.max_snapshot_payload; }
    [[nodiscard]] u32 used(u32 client_id) const {
        const auto entry = used_.find(client_id);
        return entry == used_.end() ? 0u : entry->second;
    }
    [[nodiscard]] u64 total(u32 client_id) const {
        const auto entry = total_.find(client_id);
        return entry == total_.end() ? 0u : entry->second;
    }
    [[nodiscard]] u32 remaining(u32 client_id) const {
        if (unlimited()) {
            return 0xFFFFFFFFu;
        }
        const u32 consumed = used(client_id);
        return consumed >= limit() ? 0u : limit() - consumed;
    }

    [[nodiscard]] bool consume(u32 client_id, u32 bytes) {
        if (unlimited()) {
            total_[client_id] += bytes;
            return true;
        }
        const u32 consumed = used(client_id);
        if (consumed + bytes > limit()) {
            return false;
        }
        used_[client_id] = consumed + bytes;
        total_[client_id] += bytes;
        return true;
    }

    void remove_client(u32 client_id) {
        used_.erase(client_id);
        total_.erase(client_id);
        // Removing a client is a reset for that client only.
        enforcement_.erase(client_id);
    }

    [[nodiscard]] const BandwidthSettings& settings() const noexcept { return settings_; }

    // Opt-in observer for enforcement/allotment changes. Null by default so
    // existing sessions keep their exact behavior; install one to be told when
    // enforcement turns on/off and what allotment to apply (or drop when the
    // enforcing flag is false).
    //

    // (DownlinkBandwidthAllocatorSubsystem.cpp): release service rate limits
    // when the bandwidth allocator stops enforcing mid-match.
    using EnforcementObserver = void (*)(void* user, u32 client_id, f64 kbps, bool enforcing);

    void set_enforcement_observer(EnforcementObserver observer, void* user = nullptr) noexcept {
        enforcement_observer_ = observer;
        enforcement_user_ = user;
    }
    [[nodiscard]] EnforcementObserver enforcement_observer() const noexcept {
        return enforcement_observer_;
    }

    // Nominal bandwidth as kilobits per second (0 when unlimited). Handy for
    // callers that pass an explicit allotment to notify_if_needed(). Whale has
    // no cvar presets, so this derives from bytes_per_second (which the
    // replication server has already scaled by the active proportion) rather
    // than from a cvar; that is the documented deviation.
    [[nodiscard]] f64 kbps() const noexcept {
        return static_cast<f64>(settings_.bytes_per_second) * 8.0 / 1000.0;
    }

    // One pass of the enforcement notification pump for a single client.
    // The two-argument form derives the enforcing state from the settings;
    // the explicit form lets callers drive the state machine directly.
    // `kbps` is the allotment this pass produced. A non-positive value is an
    // early-out: no callback runs and the pending transition is not consumed.
    void notify_if_needed(u32 client_id, f64 kbps) {
        notify_if_needed(client_id, kbps, !unlimited());
    }

    void notify_if_needed(u32 client_id, f64 kbps, bool enforcing) {
        EnforcementState& state = enforcement_[client_id];
        const bool enforcement_changed = enforcing != state.was_enforcing;
        if (enforcement_changed) {
            state.force_callback = true;
        }
        if (kbps <= 0.0) {
            // No budget delivered this pass: keep the force flag set and leave
            // was_enforcing stale so the next pass retries the transition.
            return;
        }
        // While disabled there is no limit to update, so only a forced push
        // (transition or reset) is allowed through. This keeps observers
        // silent for the whole time enforcement is off.
        const bool value_changed = enforcing && kbps != state.last_kbps;
        if (state.force_callback || enforcement_changed || value_changed) {
            if (enforcement_observer_ != nullptr) {
                enforcement_observer_(enforcement_user_, client_id, kbps, enforcing);
            }
            state.last_kbps = kbps;
            state.force_callback = false;
            // Recorded only after callbacks run, so an early-out pass retries.
            state.was_enforcing = enforcing;
        }
    }

private:
    struct EnforcementState {
        // Fresh clients push on their first delivering pass; configure() and
        // remove_client() re-create this state, which is their reset behavior.
        bool was_enforcing = false;
        bool force_callback = true;
        f64 last_kbps = 0.0;
    };

    BandwidthSettings settings_{};
    std::map<u32, u32> used_;
    std::map<u32, u64> total_;
    std::map<u32, EnforcementState> enforcement_;
    EnforcementObserver enforcement_observer_ = nullptr;
    void* enforcement_user_ = nullptr;
};

} // namespace whale::net
