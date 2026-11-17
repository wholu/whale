#include "test_framework.h"
#include "whale/net/NetLagCompensation.h"
#include "whale/net/NetMetrics.h"

#include <cmath>
#include <limits>

using namespace whale;
using namespace whale::net;

namespace {

CapsuleTransform capsule_at(f32 x, f32 y, f32 z, bool alive = true) {
    CapsuleTransform capsule;
    capsule.feet = Vec3{x, y, z};
    capsule.radius = 0.35f;
    capsule.half_height = 0.60f;
    capsule.alive = alive;
    return capsule;
}

} // namespace

TEST_CASE(test_lagcomp_rewind_time) {
    RewindPolicy policy;
    const RewindTargetTime normal = compute_rewind_time(policy, 10.0, 0.100);
    CHECK_NEAR(normal.requested_time, 9.850, 1.0e-9);
    CHECK_NEAR(normal.target_time, 9.850, 1.0e-9);
    CHECK_NEAR(normal.rewind_seconds, 0.150, 1.0e-9);
    CHECK(!normal.clamped_by_policy);

    const RewindTargetTime clamped = compute_rewind_time(policy, 10.0, 1.0);
    CHECK(clamped.clamped_by_policy);
    CHECK_NEAR(clamped.target_time, 9.750, 1.0e-9);
    CHECK_NEAR(clamped.rewind_seconds, 0.250, 1.0e-9);

    const RewindTargetTime negative = compute_rewind_time(policy, 10.0, -5.0);
    CHECK_NEAR(negative.target_time, 9.900, 1.0e-9);
    CHECK(!negative.clamped_by_policy);
}

TEST_CASE(test_lagcomp_sphere_history_rewinds_projectiles) {
    SphereHistory history(8, 2);
    REQUIRE(history.record(101, 0, 0.0, SphereTransform{Vec3{0.0f, 1.0f, 0.0f}, 0.15f}));
    REQUIRE(history.record(101, 1, 1.0, SphereTransform{Vec3{20.0f, 1.0f, 0.0f}, 0.15f}));
    CHECK(history.sample_count(101) == 2u);

    SphereSample sample;
    REQUIRE(history.sample(101, 0.5, sample));
    CHECK(sample.found);
    CHECK(sample.interpolated);
    CHECK_NEAR(sample.center.x, 10.0, 1.0e-4);
    CHECK_NEAR(sample.center.y, 1.0, 1.0e-5);
    CHECK_NEAR(sample.radius, 0.15, 1.0e-5);

    REQUIRE(history.sample(101, 1.0, sample));
    CHECK_NEAR(sample.center.x, 20.0, 1.0e-4);
    CHECK(!history.sample(999, 0.5, sample));

    // Ids that do not fit the u32 slot space are rejected rather than truncated.
    CHECK(!history.record(static_cast<u64>(kInvalidPlayer) + 1u, 2, 2.0, SphereTransform{}));

    history.remove(101);
    CHECK(history.sample_count(101) == 0u);
}

TEST_CASE(test_lagcomp_history_interpolates_and_overwrites) {
    CapsuleHistory history(4, 2);
    CHECK(history.record(7, 0, 0.0, capsule_at(0.0f, 0.0f, 0.0f)));
    CHECK(history.record(7, 1, 1.0, capsule_at(2.0f, 0.0f, 0.0f)));
    CHECK(history.record(7, 2, 2.0, capsule_at(4.0f, 0.0f, 0.0f)));
    CHECK(history.sample_count(7) == 3);
    CHECK_NEAR(history.span_seconds(), 2.0, 1.0e-9);

    RewindSample sample;
    REQUIRE(history.sample(7, 1.5, sample));
    CHECK(sample.found);
    CHECK(sample.interpolated);
    CHECK_NEAR(sample.capsule.feet.x, 3.0, 1.0e-5);
    CHECK_NEAR(sample.alpha, 0.5, 1.0e-5);

    CHECK(history.record(7, 3, 3.0, capsule_at(6.0f, 0.0f, 0.0f)));
    CHECK(history.sample_count(7) == 4);

    CHECK(history.record(7, 4, 4.0, capsule_at(8.0f, 0.0f, 0.0f)));
    CHECK(history.sample_count(7) == 4);
    REQUIRE(history.sample(7, 0.0, sample));
    CHECK(sample.clamped);
    CHECK_NEAR(sample.capsule.feet.x, 2.0, 1.0e-5);

    REQUIRE(history.latest(7, sample));
    CHECK_NEAR(sample.capsule.feet.x, 8.0, 1.0e-5);

    Array<PlayerId> ids;
    CHECK(history.player_ids(ids));
    CHECK(ids.size() == 1);
    CHECK(ids[0] == 7);

    history.remove(7);
    CHECK(history.sample_count(7) == 0);
    CHECK(!history.latest(7, sample));
}

TEST_CASE(test_lagcomp_newest_sample_slack_uses_the_configured_tick) {
    // A 30 Hz server must treat a request within 1/30 s of the newest sample as current. The
    // old fixed 1/60 s slack reported the same request as stale and rejected a valid hit.
    CapsuleHistory history(8, 2, 1.0 / 30.0);
    CHECK_NEAR(history.tick_seconds(), 1.0 / 30.0, 1.0e-12);
    CHECK(history.record(7, 0, 0.0, capsule_at(1.0f, 0.0f, 0.0f)));

    RewindSample sample;
    REQUIRE(history.sample(7, 0.020, sample));
    CHECK(sample.found);
    CHECK(!sample.clamped);
    REQUIRE(history.sample(7, 0.040, sample));
    CHECK(sample.found);
    CHECK(sample.clamped);

    // The default constructor keeps the 60 Hz contract: 20 ms is more than one tick ahead.
    CapsuleHistory sixty(8, 2);
    CHECK_NEAR(sixty.tick_seconds(), 1.0 / 60.0, 1.0e-12);
    CHECK(sixty.record(7, 0, 0.0, capsule_at(1.0f, 0.0f, 0.0f)));
    REQUIRE(sixty.sample(7, 0.020, sample));
    CHECK(sample.clamped);
    REQUIRE(sixty.sample(7, 0.010, sample));
    CHECK(!sample.clamped);

    // A non-positive or non-finite tick falls back to 60 Hz instead of producing a zero slack.
    CapsuleHistory zero(8, 2, 0.0);
    CHECK_NEAR(zero.tick_seconds(), 1.0 / 60.0, 1.0e-12);
    CapsuleHistory nan(8, 2, std::numeric_limits<f64>::quiet_NaN());
    CHECK_NEAR(nan.tick_seconds(), 1.0 / 60.0, 1.0e-12);
}

TEST_CASE(test_lagcomp_history_rejects_and_bounds) {
    CapsuleHistory history(60, 2);
    CHECK(!history.record(kInvalidPlayer, 0, 0.0, capsule_at(0.0f, 0.0f, 0.0f)));
    CHECK(history.record(1, 0, 0.0, capsule_at(0.0f, 0.0f, 0.0f)));
    CHECK(history.record(1, 1, 1.0, capsule_at(0.0f, 0.0f, 0.0f)));
    CHECK(!history.record(1, 0, 0.0, capsule_at(0.0f, 0.0f, 0.0f)));
    CHECK(history.record(1, 1, 1.0, capsule_at(3.0f, 0.0f, 0.0f)));

    RewindSample sample;
    REQUIRE(history.latest(1, sample));
    CHECK_NEAR(sample.capsule.feet.x, 3.0, 1.0e-6);

    CHECK(history.record(2, 0, 0.0, capsule_at(0.0f, 0.0f, 0.0f)));
    CHECK(!history.record(3, 0, 0.0, capsule_at(0.0f, 0.0f, 0.0f))); // max_players = 2

    CapsuleHistory full(2, 1);
    CHECK(full.record(1, 0, 0.0, capsule_at(0.0f, 0.0f, 0.0f)));
    CHECK(full.record(1, 1, 1.0, capsule_at(1.0f, 0.0f, 0.0f)));
    CHECK(full.record(1, 2, 2.0, capsule_at(2.0f, 0.0f, 0.0f)));
    CHECK(full.memory_bytes() < 4096);
}

TEST_CASE(test_lagcomp_raycast_capsule) {
    const CapsuleTransform capsule = capsule_at(0.0f, 0.0f, 0.0f);

    Ray horizontal;
    horizontal.origin = Vec3{-5.0f, 0.95f, 0.0f};
    horizontal.direction = Vec3::unit_x();
    horizontal.max_distance = 20.0f;
    CapsuleRayHit hit = raycast_capsule(horizontal, capsule);
    REQUIRE(hit.hit);
    CHECK_NEAR(hit.distance, 4.65, 1.0e-4);
    CHECK_NEAR(hit.point.x, -0.35, 1.0e-4);

    Ray vertical;
    vertical.origin = Vec3{0.0f, 5.0f, 0.0f};
    vertical.direction = Vec3{0.0f, -1.0f, 0.0f};
    hit = raycast_capsule(vertical, capsule);
    REQUIRE(hit.hit);
    CHECK_NEAR(hit.point.y, 1.90, 1.0e-4);

    Ray miss = horizontal;
    miss.origin.y = 3.0f;
    CHECK(!raycast_capsule(miss, capsule).hit);

    Ray inside;
    inside.origin = Vec3{0.0f, 0.95f, 0.0f};
    hit = raycast_capsule(inside, capsule);
    REQUIRE(hit.hit);
    CHECK_NEAR(hit.distance, 0.0, 1.0e-6);

    Ray behind = horizontal;
    behind.origin = Vec3{5.0f, 0.95f, 0.0f};
    behind.direction = Vec3::unit_x();
    CHECK(!raycast_capsule(behind, capsule).hit);

    CapsuleRayHit limited = raycast_capsule(Ray{Vec3{-5.0f, 0.95f, 0.0f}, Vec3::unit_x(), 2.0f}, capsule);
    CHECK(!limited.hit);
}

TEST_CASE(test_net_lagcomp) {
    CapsuleHistory history(90, 4);
    // Player 1 moves along +Z at 4 m/s. Player 0 is the shooter at the origin
    // and must never be a target.
    for (u32 tick = 0; tick <= 90; ++tick) {
        const f64 time = static_cast<f64>(tick) / 60.0;
        (void)history.record(0, tick, time, capsule_at(0.0f, 0.0f, 0.0f));
        (void)history.record(1, tick, time, capsule_at(5.0f, 0.0f, static_cast<f32>(time * 4.0)));
    }

    HitValidator validator;
    HitscanRequest request;
    request.shooter = 0;
    request.origin = Vec3{0.0f, 0.95f, 0.0f};
    const Vec3 client_target{5.0f, 0.95f, 3.2f}; // server time 0.8, 100 ms interpolation
    request.direction = normalize(client_target - request.origin);
    request.max_distance = 50.0f;
    request.server_time = 1.0;
    request.rtt_seconds = 0.2; // 100 ms each way

    HitClaim claim;
    claim.target = 1;
    claim.point = client_target;

    const HitValidation rewound = validator.validate(history, request, &claim);
    CHECK(rewound.hit);
    CHECK(rewound.target == 1);
    CHECK_NEAR(rewound.rewound_time, 0.8, 0.02);
    CHECK(rewound.claim_checked);
    CHECK(rewound.claim_accepted);
    CHECK(rewound.shooter_skips == 1);
    CHECK(rewound.targets_with_history == 1);

    // With no rewind the same ray must miss the current position.
    HitValidator current;
    RewindPolicy no_delay = current.policy();
    no_delay.interpolation_delay_seconds = 0.0;
    current.set_policy(no_delay);
    HitscanRequest current_request = request;
    current_request.rtt_seconds = 0.0;
    const HitValidation now = current.validate(history, current_request, &claim);
    CHECK(!now.hit);

    // Wrong target identity is rejected even when the ray hits.
    HitClaim wrong = claim;
    wrong.target = 0;
    const HitValidation wrong_target = validator.validate(history, request, &wrong);
    CHECK(!wrong_target.claim_accepted);

    // The shooter alone is never a target.
    CapsuleHistory shooter_only(90, 2);
    for (u32 tick = 0; tick <= 90; ++tick) {
        (void)shooter_only.record(0, tick, static_cast<f64>(tick) / 60.0, capsule_at(0.0f, 0.0f, 0.0f));
    }
    const HitValidation only = validator.validate(shooter_only, request, &claim);
    CHECK(!only.hit);
    CHECK(only.reject == HitRejectReason::ShooterOnly);

    // The 250 ms clamp is respected for huge RTT.
    HitscanRequest huge = request;
    huge.rtt_seconds = 2.0;
    const HitValidation clamped = validator.validate(history, huge, &claim);
    CHECK(clamped.clamped_by_policy);
    CHECK(clamped.rewind_seconds <= 0.2501);
    CHECK(clamped.rewound_time >= request.server_time - 0.2501);

    CHECK(validator.metrics().requests == 4);
    CHECK(validator.metrics().claims_accepted == 2);
    CHECK(validator.metrics().shooter_skips == 4);
    CHECK(validator.metrics().policy_clamps == 1);
}

TEST_CASE(test_lagcomp_rewind_accepts_inside_window_and_rejects_outside) {
    CapsuleHistory history(60, 2);
    constexpr PlayerId kShooter = 0;
    constexpr PlayerId kTarget = 1;
    // One second of history at 60 Hz. The target moves +Z at 4 m/s.
    for (u32 tick = 0; tick <= 60; ++tick) {
        const f64 time = static_cast<f64>(tick) / 60.0;
        (void)history.record(kShooter, tick, time, capsule_at(0.0f, 0.0f, 0.0f));
        (void)history.record(kTarget, tick, time, capsule_at(5.0f, 0.0f, static_cast<f32>(time * 4.0)));
    }

    HitValidator validator;
    HitscanRequest request;
    request.shooter = kShooter;
    request.origin = Vec3{0.0f, 0.95f, 0.0f};
    request.max_distance = 50.0f;
    request.server_time = 0.95; // 57 ticks
    request.rtt_seconds = 0.2;  // 100 ms one-way + 100 ms interpolation => 0.75

    HitClaim claim;
    claim.target = kTarget;
    claim.point = Vec3{5.0f, 0.95f, 3.0f};
    request.direction = normalize(claim.point - request.origin);
    const HitValidation inside = validator.validate(history, request, &claim);
    CHECK(inside.hit);
    CHECK(inside.target == kTarget);
    CHECK_NEAR(inside.rewound_time, 0.75, 0.02);
    CHECK(inside.rewind_seconds <= 0.2501);
    CHECK(inside.claim_accepted);

    // A claim from 600 ms ago is outside the 250 ms policy clamp. The same
    // ray now misses the clamped pose instead of validating a stale hit.
    HitscanRequest stale = request;
    stale.rtt_seconds = 2.0;                   // policy clamp to server_time - 250 ms
    const Vec3 stale_point{5.0f, 0.95f, 1.6f}; // target at z 1.6 around 400 ms
    stale.direction = normalize(stale_point - stale.origin);
    HitClaim stale_claim;
    stale_claim.target = kTarget;
    stale_claim.point = stale_point;
    const HitValidation outside = validator.validate(history, stale, &stale_claim);
    CHECK(!outside.hit);
    CHECK(outside.clamped_by_policy);
    CHECK(outside.rewind_seconds <= 0.2501);
    CHECK_NEAR(outside.rewound_time, 0.70, 0.02);

    // Requesting a server time beyond the retained history (or a target with
    // no samples) is rejected rather than clamped onto the newest pose.
    HitscanRequest past = request;
    past.server_time = 10.0;
    past.rtt_seconds = 0.0;
    const HitValidation no_history = validator.validate(history, past);
    CHECK(!no_history.hit);
    CHECK(no_history.reject == HitRejectReason::NoHistory);

    CapsuleHistory one_sample(60, 2);
    (void)one_sample.record(kTarget, 0, 0.0, capsule_at(5.0f, 0.0f, 0.0f));
    const HitValidation too_new = validator.validate(one_sample, request);
    CHECK(!too_new.hit);
    CHECK(too_new.reject == HitRejectReason::NoHistory);
}

TEST_CASE(test_lagcomp_hit_validation_rejects_bad_input) {
    CapsuleHistory history(8, 2);
    for (u32 tick = 0; tick <= 8; ++tick) {
        (void)history.record(1, tick, static_cast<f64>(tick) / 60.0, capsule_at(1.0f, 0.0f, 0.0f));
    }
    HitValidator validator;
    HitscanRequest request;
    request.shooter = 0;
    request.origin = Vec3{0.0f, 0.95f, 0.0f};
    request.direction = Vec3::unit_x();
    request.max_distance = 20.0f;
    request.server_time = 0.1;
    request.rtt_seconds = 0.1;

    HitscanRequest nan = request;
    nan.direction = Vec3{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f};
    CHECK(validator.validate(history, nan).reject == HitRejectReason::InvalidRay);

    HitscanRequest negative_rtt = request;
    negative_rtt.rtt_seconds = -0.01;
    CHECK(validator.validate(history, negative_rtt).reject == HitRejectReason::InvalidRay);

    CapsuleHistory empty(8, 2);
    CHECK(validator.validate(empty, request).reject == HitRejectReason::NoTargets);

    CapsuleHistory partial(8, 2);
    (void)partial.record(1, 0, 0.0, capsule_at(1.0f, 0.0f, 0.0f));
    HitscanRequest old = request;
    old.server_time = 10.0;
    const HitValidation stale = validator.validate(partial, old);
    CHECK(!stale.hit);
    CHECK(stale.reject == HitRejectReason::NoHistory);
}

TEST_CASE(test_lagcomp_metric_percentiles) {
    Array<f64> values{1.0, 2.0, 3.0, 4.0, 5.0};
    const PercentileSummary summary = summarize_percentiles(std::move(values));
    CHECK(summary.count == 5);
    CHECK_NEAR(summary.p50, 3.0, 1.0e-9);
    CHECK_NEAR(summary.p99, 4.96, 1.0e-9);
    CHECK_NEAR(summary.mean, 3.0, 1.0e-9);
    CHECK_NEAR(summary.min, 1.0, 1.0e-9);
    CHECK_NEAR(summary.max, 5.0, 1.0e-9);
}
