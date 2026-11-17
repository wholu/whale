#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"

namespace whale::net {

// Player identity is a session-scoped slot assigned by the server. The shared
// design puts this in NetTypes.h; the networking modules are not merged yet, so the
// alias lives here and should move to NetTypes.h at rebase time without
// changing any call site.
using PlayerId = u32;
using NetTick = u32;

inline constexpr PlayerId kInvalidPlayer = 0xFFFFFFFFu;

// Capsule proxy used by lag compensation. `feet` matches
// physics::CharacterState::position. The capsule is centred on
// feet + up * (half_height + radius); `half_height` is the cylinder half
// height, matching physics::CharacterDesc. Lag compensation only ever reads
// this value type; it never touches Jolt or the live character.
struct CapsuleTransform {
    Vec3 feet{};
    Quat rotation = Quat::identity();
    f32 radius = 0.30f;
    f32 half_height = 0.60f;
    bool alive = true;

    [[nodiscard]] Vec3 axis() const noexcept { return rotation.rotate(Vec3::unit_y()); }
    [[nodiscard]] Vec3 center() const noexcept { return feet + axis() * (half_height + radius); }
    [[nodiscard]] Vec3 segment_a() const noexcept { return center() + axis() * half_height; }
    [[nodiscard]] Vec3 segment_b() const noexcept { return center() - axis() * half_height; }
};

struct HistorySample {
    NetTick tick = 0;
    f64 time = 0.0; // server seconds
    CapsuleTransform capsule{};
};

// Projectile proxy for lag compensation. A projectile is a sphere, so it maps
// onto the capsule history by setting half_height = 0: CapsuleTransform::center()
// then equals the sphere centre and the capsule segment degenerates to a point.
struct SphereTransform {
    Vec3 center{};
    f32 radius = 0.15f;
    bool alive = true;

    [[nodiscard]] CapsuleTransform as_capsule() const noexcept {
        CapsuleTransform capsule;
        capsule.feet = center - Vec3{0.0f, radius, 0.0f};
        capsule.radius = radius;
        capsule.half_height = 0.0f;
        capsule.alive = alive;
        return capsule;
    }
};

struct SphereSample {
    Vec3 center{};
    f32 radius = 0.0f;
    f64 time = 0.0;
    bool found = false;
    bool interpolated = false;
    bool clamped = false;
};

// Result of sampling the history at a requested server time. `time` is the
// clamped sample time, `alpha` is the interpolation weight between `tick` and
// the next sample. `clamped` means the requested time fell outside the ring.
struct RewindSample {
    CapsuleTransform capsule{};
    NetTick tick = 0;
    f64 time = 0.0;
    f32 alpha = 0.0f;
    bool interpolated = false;
    bool clamped = false;
    bool found = false;
};

struct RewindPolicy {
    // M18 section 8: keep one second of capsule history, clamp a rewind to
    // 250 ms, and use the client's interpolation delay as an extra offset.
    f64 max_rewind_seconds = 0.250;
    f64 interpolation_delay_seconds = 0.100;
    f64 max_claim_error_meters = 0.05;
    f64 max_rtt_seconds = 1.0;
};

struct RewindTargetTime {
    f64 requested_time = 0.0; // server_time - rtt/2 - interpolation delay
    f64 target_time = 0.0;    // after the policy clamp
    f64 rewind_seconds = 0.0;
    bool clamped_by_policy = false;
};

// Pure function so it can be unit-tested without a history. Invalid / negative
// RTT is treated as zero and huge RTT is clamped by max_rewind_seconds.
[[nodiscard]] RewindTargetTime compute_rewind_time(const RewindPolicy& policy, f64 server_time,
                                                   f64 rtt_seconds) noexcept;

// Narrow interface the prediction/replication lanes can implement or replace.
// The N3 implementation is a fixed-size per-player ring; a future N1/N2
// integration can back it with the snapshot/replication buffers.
class IRewindHistory {
public:
    virtual ~IRewindHistory() = default;

    // Returns false when the sample was rejected (full history, old tick, or
    // invalid player). Callers must never assert on a rejected sample.
    [[nodiscard]] virtual bool record(PlayerId player, NetTick tick, f64 server_time,
                                      const CapsuleTransform& capsule) = 0;
    virtual void remove(PlayerId player) = 0;
    virtual void clear() = 0;

    [[nodiscard]] virtual bool sample(PlayerId player, f64 target_time, RewindSample& out) const = 0;
    [[nodiscard]] virtual bool latest(PlayerId player, RewindSample& out) const = 0;
    [[nodiscard]] virtual bool player_ids(Array<PlayerId>& out) const = 0;

    [[nodiscard]] virtual u32 sample_count(PlayerId player) const = 0;
    [[nodiscard]] virtual f64 span_seconds() const = 0;
    [[nodiscard]] virtual u64 memory_bytes() const = 0;
};

// One second at 60 Hz by default. Each player gets its own ring; recording
// reuses fixed storage so the 30-minute soak has a flat allocation profile.
class CapsuleHistory final : public IRewindHistory {
public:
    static constexpr u32 kDefaultTicks = 60;
    static constexpr u32 kDefaultPlayers = 16;

    explicit CapsuleHistory(u32 ticks = kDefaultTicks, u32 max_players = kDefaultPlayers,
                            f64 tick_seconds = 1.0 / 60.0);

    [[nodiscard]] bool record(PlayerId player, NetTick tick, f64 server_time,
                              const CapsuleTransform& capsule) override;
    void remove(PlayerId player) override;
    void clear() override;

    [[nodiscard]] bool sample(PlayerId player, f64 target_time, RewindSample& out) const override;
    [[nodiscard]] bool latest(PlayerId player, RewindSample& out) const override;
    [[nodiscard]] bool player_ids(Array<PlayerId>& out) const override;

    [[nodiscard]] u32 sample_count(PlayerId player) const override;
    [[nodiscard]] f64 span_seconds() const override;
    [[nodiscard]] u64 memory_bytes() const override;

    [[nodiscard]] u32 ticks() const noexcept { return ticks_; }
    [[nodiscard]] u32 max_players() const noexcept { return max_players_; }
    // Tick length used for the newest-sample slack. The caller must pass the same value used to
    // record samples; otherwise a request within one tick is reported as stale at non-60 Hz.
    [[nodiscard]] f64 tick_seconds() const noexcept { return tick_seconds_; }

private:
    struct PlayerRing {
        PlayerId id = kInvalidPlayer;
        Array<HistorySample> samples;
        u32 head = 0;
        u32 count = 0;
    };

    [[nodiscard]] PlayerRing* find(PlayerId player);
    [[nodiscard]] const PlayerRing* find(PlayerId player) const;
    [[nodiscard]] static const HistorySample& at(const PlayerRing& ring, u32 chronological_index);

    Array<PlayerRing> players_;
    u32 ticks_ = kDefaultTicks;
    u32 max_players_ = kDefaultPlayers;
    f64 tick_seconds_ = 1.0 / 60.0;
};

// Projectile rewind on top of the same fixed-size rings. Ids are projectile
// ids rather than player slots; the sphere is stored as a zero-length capsule
// so interpolation and the rewind policy stay identical to player proxies.
class SphereHistory {
public:
    explicit SphereHistory(u32 ticks = CapsuleHistory::kDefaultTicks,
                           u32 max_projectiles = CapsuleHistory::kDefaultPlayers,
                           f64 tick_seconds = 1.0 / 60.0)
        : history_(ticks, max_projectiles, tick_seconds) {}

    [[nodiscard]] bool record(u64 projectile, NetTick tick, f64 server_time, const SphereTransform& sphere) {
        if (projectile >= kInvalidPlayer) {
            return false;
        }
        return history_.record(static_cast<PlayerId>(projectile), tick, server_time, sphere.as_capsule());
    }
    [[nodiscard]] bool sample(u64 projectile, f64 target_time, SphereSample& out) const {
        if (projectile >= kInvalidPlayer) {
            return false;
        }
        RewindSample raw;
        if (!history_.sample(static_cast<PlayerId>(projectile), target_time, raw)) {
            return false;
        }
        out.center = raw.capsule.center();
        out.radius = raw.capsule.radius;
        out.time = raw.time;
        out.found = raw.found;
        out.interpolated = raw.interpolated;
        out.clamped = raw.clamped;
        return true;
    }
    void remove(u64 projectile) {
        if (projectile < kInvalidPlayer) {
            history_.remove(static_cast<PlayerId>(projectile));
        }
    }
    void clear() { history_.clear(); }

    [[nodiscard]] u32 sample_count(u64 projectile) const {
        return history_.sample_count(static_cast<PlayerId>(projectile));
    }
    [[nodiscard]] u64 memory_bytes() const noexcept { return history_.memory_bytes(); }

private:
    CapsuleHistory history_;
};

struct Ray {
    Vec3 origin{};
    Vec3 direction = Vec3::unit_z();
    f32 max_distance = 200.0f;
};

struct CapsuleRayHit {
    bool hit = false;
    f32 distance = 0.0f;
    Vec3 point{};
    Vec3 normal = Vec3::unit_y();
};

// Ray versus a single upright/rotated capsule. Uses the analytic cylinder plus
// two sphere caps; no physics world and no Jolt bodies are involved.
[[nodiscard]] CapsuleRayHit raycast_capsule(const Ray& ray, const CapsuleTransform& capsule) noexcept;

enum class HitRejectReason : u8 {
    None = 0,
    InvalidRay,
    NoTargets,
    NoHistory,
    ShooterOnly,
};

struct HitscanRequest {
    PlayerId shooter = kInvalidPlayer;
    Vec3 origin{};
    Vec3 direction = Vec3::unit_z();
    f32 max_distance = 200.0f;
    f64 server_time = 0.0;
    f64 rtt_seconds = 0.0;
};

// The target and point the client says it hit. The server validates identity
// and that the point lies on the rewound ray; it never accepts damage from the
// payload alone.
struct HitClaim {
    PlayerId target = kInvalidPlayer;
    Vec3 point{};
};

struct HitValidation {
    bool hit = false;
    PlayerId target = kInvalidPlayer;
    Vec3 point{};
    Vec3 normal = Vec3::unit_y();
    f32 distance = 0.0f;

    NetTick rewound_tick = 0;
    f64 requested_time = 0.0;
    f64 rewound_time = 0.0;
    f64 rewind_seconds = 0.0;
    bool clamped_by_policy = false;
    bool clamped_by_history = false;
    bool interpolated = false;

    HitRejectReason reject = HitRejectReason::None;
    bool claim_checked = false;
    bool claim_accepted = false;
    f64 claim_error_meters = 0.0;

    u32 targets_considered = 0;
    u32 targets_with_history = 0;
    u32 shooter_skips = 0;
};

struct HitValidationMetrics {
    u64 requests = 0;
    u64 hits = 0;
    u64 misses = 0;
    u64 rejected = 0;
    u64 shooter_skips = 0;
    u64 policy_clamps = 0;
    u64 history_clamps = 0;
    u64 interpolated_samples = 0;
    u64 missing_history = 0;
    u64 claim_checks = 0;
    u64 claims_accepted = 0;
    u64 claims_rejected = 0;
    f64 total_rewind_seconds = 0.0;
    f64 max_rewind_seconds = 0.0;
    f64 max_claim_error_meters = 0.0;
};

// Server-side validator. `validate` records into metrics() as a side effect so
// the soak harness cannot forget a counter; reset_metrics clears the window.
class HitValidator {
public:
    explicit HitValidator(RewindPolicy policy = {});

    [[nodiscard]] HitValidation validate(const IRewindHistory& history, const HitscanRequest& request,
                                         const HitClaim* claim = nullptr);

    [[nodiscard]] const RewindPolicy& policy() const noexcept { return policy_; }
    void set_policy(const RewindPolicy& policy) noexcept { policy_ = policy; }

    [[nodiscard]] const HitValidationMetrics& metrics() const noexcept { return metrics_; }
    void reset_metrics() noexcept { metrics_ = {}; }

private:
    void note(const HitValidation& result);

    RewindPolicy policy_{};
    HitValidationMetrics metrics_{};
};

} // namespace whale::net
