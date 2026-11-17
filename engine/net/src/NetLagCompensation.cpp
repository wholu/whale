#include "whale/net/NetLagCompensation.h"

#include "whale/math/Math.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace whale::net {
namespace {

constexpr f32 kRayEpsilon = 1.0e-6f;

[[nodiscard]] bool finite(const Vec3& value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] bool finite(const Quat& value) noexcept {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) &&
           std::isfinite(value.w);
}

[[nodiscard]] bool finite(const CapsuleTransform& capsule) noexcept {
    return finite(capsule.feet) && finite(capsule.rotation) && std::isfinite(capsule.radius) &&
           std::isfinite(capsule.half_height) && capsule.radius > 0.0f && capsule.half_height >= 0.0f;
}

struct Candidate {
    bool found = false;
    f32 distance = std::numeric_limits<f32>::max();
    Vec3 point{};
    Vec3 normal = Vec3::unit_y();
};

void consider(Candidate& candidate, f32 distance, const Vec3& point, const Vec3& normal, f32 max_distance) {
    if (!(distance >= 0.0f) || distance > max_distance) {
        return;
    }
    if (candidate.found && distance >= candidate.distance) {
        return;
    }
    candidate.found = true;
    candidate.distance = distance;
    candidate.point = point;
    candidate.normal = normal;
}

// Returns the centre of the capsule segment closest to `point`. Used only for
// the "ray starts inside the capsule" case.
[[nodiscard]] Vec3 closest_on_segment(const Vec3& point, const Vec3& a, const Vec3& b) noexcept {
    const Vec3 ba = b - a;
    const f32 length_squared_ba = dot(ba, ba);
    if (length_squared_ba <= kRayEpsilon) {
        return a;
    }
    const f32 t = clamp(dot(point - a, ba) / length_squared_ba, 0.0f, 1.0f);
    return a + ba * t;
}

} // namespace

RewindTargetTime compute_rewind_time(const RewindPolicy& policy, f64 server_time, f64 rtt_seconds) noexcept {
    RewindTargetTime result{};
    if (!std::isfinite(server_time)) {
        server_time = 0.0;
    }
    if (!std::isfinite(rtt_seconds) || rtt_seconds < 0.0) {
        rtt_seconds = 0.0;
    }

    const f64 max_rewind = std::max(policy.max_rewind_seconds, 0.0);
    const f64 interpolation_delay = std::max(policy.interpolation_delay_seconds, 0.0);

    result.requested_time = server_time - rtt_seconds * 0.5 - interpolation_delay;
    result.target_time = result.requested_time;

    if (result.target_time > server_time) {
        result.target_time = server_time;
    }
    if (server_time - result.target_time > max_rewind) {
        result.target_time = server_time - max_rewind;
        result.clamped_by_policy = true;
    }

    result.rewind_seconds = server_time - result.target_time;
    return result;
}

CapsuleHistory::CapsuleHistory(u32 ticks, u32 max_players, f64 tick_seconds)
    : ticks_(std::max(ticks, 1u)),
      max_players_(std::max(max_players, 1u)),
      tick_seconds_(std::isfinite(tick_seconds) && tick_seconds > 0.0
                        ? std::clamp(tick_seconds, 0.001, 1.0)
                        : (1.0 / 60.0)) {}

CapsuleHistory::PlayerRing* CapsuleHistory::find(PlayerId player) {
    for (PlayerRing& ring : players_) {
        if (ring.id == player) {
            return &ring;
        }
    }
    return nullptr;
}

const CapsuleHistory::PlayerRing* CapsuleHistory::find(PlayerId player) const {
    for (const PlayerRing& ring : players_) {
        if (ring.id == player) {
            return &ring;
        }
    }
    return nullptr;
}

const HistorySample& CapsuleHistory::at(const PlayerRing& ring, u32 chronological_index) {
    WHALE_ASSERT(ring.count > 0, "history ring has no samples");
    WHALE_ASSERT(chronological_index < ring.count, "history index out of range");
    const u32 capacity = static_cast<u32>(ring.samples.size());
    const u32 index = (ring.head + capacity - ring.count + 1 + chronological_index) % capacity;
    return ring.samples[index];
}

bool CapsuleHistory::record(PlayerId player, NetTick tick, f64 server_time, const CapsuleTransform& capsule) {
    if (player == kInvalidPlayer || !std::isfinite(server_time) || !finite(capsule)) {
        return false;
    }

    PlayerRing* ring = find(player);
    if (ring == nullptr) {
        if (players_.size() >= max_players_) {
            return false;
        }
        PlayerRing fresh;
        fresh.id = player;
        fresh.samples.resize(ticks_);
        players_.push_back(std::move(fresh));
        ring = &players_.back();
    }

    HistorySample sample{tick, server_time, capsule};

    if (ring->count == 0) {
        ring->head = 0;
        ring->samples[0] = sample;
        ring->count = 1;
        return true;
    }

    const HistorySample& newest = at(*ring, ring->count - 1);
    if (tick == newest.tick) {
        // The same tick may be corrected before the frame is published.
        const u32 newest_index = ring->head;
        ring->samples[newest_index] = sample;
        return true;
    }
    if (tick < newest.tick) {
        // Tick wrap is not handled yet; 2^32 ticks is 2.27 years at
        // 60 Hz, so the ring rejects stale writes instead of guessing.
        return false;
    }

    const u32 capacity = static_cast<u32>(ring->samples.size());
    const u32 next = (ring->head + 1u) % capacity;
    ring->head = next;
    ring->samples[next] = sample;
    if (ring->count < capacity) {
        ++ring->count;
    }
    return true;
}

void CapsuleHistory::remove(PlayerId player) {
    for (usize index = 0; index < players_.size(); ++index) {
        if (players_[index].id == player) {
            for (usize move = index + 1; move < players_.size(); ++move) {
                players_[move - 1] = std::move(players_[move]);
            }
            players_.pop_back();
            return;
        }
    }
}

void CapsuleHistory::clear() {
    players_.clear();
}

bool CapsuleHistory::sample(PlayerId player, f64 target_time, RewindSample& out) const {
    out = {};
    const PlayerRing* ring = find(player);
    if (ring == nullptr || ring->count == 0 || !std::isfinite(target_time)) {
        return false;
    }

    const HistorySample& oldest = at(*ring, 0);
    const HistorySample& newest = at(*ring, ring->count - 1);

    if (target_time <= oldest.time) {
        out.capsule = oldest.capsule;
        out.tick = oldest.tick;
        out.time = oldest.time;
        out.alpha = 0.0f;
        out.clamped = target_time < oldest.time;
        out.found = true;
        return true;
    }
    if (target_time >= newest.time) {
        out.capsule = newest.capsule;
        out.tick = newest.tick;
        out.time = newest.time;
        out.alpha = 0.0f;
        // A request within one tick of the newest sample is current, not stale:
        // history is recorded at discrete ticks, so the newest sample is the right
        // pose for a zero-delay request. Only a request beyond that window is
        // clamped and rejected by the validator.
        out.clamped = target_time > newest.time + tick_seconds_;
        out.found = true;
        return true;
    }

    for (u32 index = 0; index + 1 < ring->count; ++index) {
        const HistorySample& first = at(*ring, index);
        const HistorySample& second = at(*ring, index + 1);
        if (target_time < first.time || target_time > second.time) {
            continue;
        }
        const f64 span = second.time - first.time;
        const f32 alpha = span > 0.0 ? static_cast<f32>((target_time - first.time) / span) : 0.0f;
        out.capsule.feet = first.capsule.feet + (second.capsule.feet - first.capsule.feet) * alpha;
        out.capsule.rotation = Quat::slerp(first.capsule.rotation, second.capsule.rotation, alpha);
        out.capsule.radius = first.capsule.radius + (second.capsule.radius - first.capsule.radius) * alpha;
        out.capsule.half_height =
            first.capsule.half_height + (second.capsule.half_height - first.capsule.half_height) * alpha;
        out.capsule.alive = first.capsule.alive && second.capsule.alive;
        out.tick = alpha >= 1.0f ? second.tick : first.tick;
        out.time = target_time;
        out.alpha = alpha;
        out.interpolated = alpha > 0.0f && alpha < 1.0f;
        out.found = true;
        return true;
    }

    // Floating point gaps between written samples fall back to the newest.
    out.capsule = newest.capsule;
    out.tick = newest.tick;
    out.time = newest.time;
    out.found = true;
    return true;
}

bool CapsuleHistory::latest(PlayerId player, RewindSample& out) const {
    out = {};
    const PlayerRing* ring = find(player);
    if (ring == nullptr || ring->count == 0) {
        return false;
    }
    const HistorySample& newest = at(*ring, ring->count - 1);
    out.capsule = newest.capsule;
    out.tick = newest.tick;
    out.time = newest.time;
    out.found = true;
    return true;
}

bool CapsuleHistory::player_ids(Array<PlayerId>& out) const {
    out.clear();
    for (const PlayerRing& ring : players_) {
        if (ring.id != kInvalidPlayer) {
            out.push_back(ring.id);
        }
    }
    return !out.empty();
}

u32 CapsuleHistory::sample_count(PlayerId player) const {
    const PlayerRing* ring = find(player);
    return ring != nullptr ? ring->count : 0;
}

f64 CapsuleHistory::span_seconds() const {
    f64 span = 0.0;
    for (const PlayerRing& ring : players_) {
        if (ring.count < 2) {
            continue;
        }
        const HistorySample& oldest = at(ring, 0);
        const HistorySample& newest = at(ring, ring.count - 1);
        span = std::max(span, newest.time - oldest.time);
    }
    return span;
}

u64 CapsuleHistory::memory_bytes() const {
    u64 bytes = static_cast<u64>(players_.capacity()) * sizeof(PlayerRing);
    for (const PlayerRing& ring : players_) {
        bytes += static_cast<u64>(ring.samples.capacity()) * sizeof(HistorySample);
    }
    return bytes;
}

CapsuleRayHit raycast_capsule(const Ray& ray, const CapsuleTransform& capsule) noexcept {
    CapsuleRayHit result{};
    if (!finite(ray.origin) || !finite(ray.direction) || !std::isfinite(ray.max_distance) ||
        ray.max_distance <= 0.0f || !finite(capsule)) {
        return result;
    }

    const f32 direction_length_squared = length_squared(ray.direction);
    if (!(direction_length_squared > kRayEpsilon)) {
        return result;
    }
    const Vec3 direction = ray.direction / std::sqrt(direction_length_squared);

    const Vec3 a = capsule.segment_a();
    const Vec3 b = capsule.segment_b();
    const Vec3 ba = b - a;
    const f32 baba = dot(ba, ba);
    const f32 radius_squared = capsule.radius * capsule.radius;
    const f32 max_distance = ray.max_distance;

    // Starting inside the capsule is a hit at the ray origin. This keeps the
    // result well-defined and never lets a target behind the shooter be hit.
    const Vec3 closest = closest_on_segment(ray.origin, a, b);
    if (length_squared(ray.origin - closest) <= radius_squared) {
        result.hit = true;
        result.distance = 0.0f;
        result.point = ray.origin;
        const Vec3 offset = ray.origin - closest;
        result.normal = length_squared(offset) > kRayEpsilon ? normalize(offset) : Vec3::unit_y();
        return result;
    }

    Candidate candidate;

    // Analytic infinite cylinder, restricted to the segment's axial range.
    if (baba > kRayEpsilon) {
        const Vec3 oa = ray.origin - a;
        const f32 bard = dot(ba, direction);
        const f32 baoa = dot(ba, oa);
        const Vec3 direction_perp = direction - ba * (bard / baba);
        const Vec3 oa_perp = oa - ba * (baoa / baba);
        const f32 qa = dot(direction_perp, direction_perp);
        const f32 qb = 2.0f * dot(direction_perp, oa_perp);
        const f32 qc = dot(oa_perp, oa_perp) - radius_squared;

        if (qa > kRayEpsilon) {
            const f32 discriminant = qb * qb - 4.0f * qa * qc;
            if (discriminant >= 0.0f) {
                const f32 root = std::sqrt(discriminant);
                const f32 t = (-qb - root) / (2.0f * qa);
                if (t >= 0.0f) {
                    const f32 axial = (baoa + t * bard) / baba;
                    if (axial >= 0.0f && axial <= 1.0f) {
                        const Vec3 point = ray.origin + direction * t;
                        const Vec3 axis_point = a + ba * axial;
                        consider(candidate, t, point, normalize(point - axis_point), max_distance);
                    }
                }
            }
        }
    }

    // Two spherical caps. A sphere hit only counts on its outward hemisphere.
    const auto sphere_hit = [&](const Vec3& center, const Vec3& outward) {
        const Vec3 oc = ray.origin - center;
        const f32 half_b = dot(direction, oc);
        const f32 c = dot(oc, oc) - radius_squared;
        const f32 discriminant = half_b * half_b - c;
        if (discriminant < 0.0f) {
            return;
        }
        const f32 root = std::sqrt(discriminant);
        const f32 roots[2] = {-half_b - root, -half_b + root};
        for (const f32 t : roots) {
            if (t < 0.0f || t > max_distance) {
                continue;
            }
            const Vec3 point = ray.origin + direction * t;
            if (baba > kRayEpsilon && dot(point - center, outward) < -kRayEpsilon) {
                continue;
            }
            consider(candidate, t, point, normalize(point - center), max_distance);
        }
    };

    if (baba > kRayEpsilon) {
        sphere_hit(a, -normalize(ba));
        sphere_hit(b, normalize(ba));
    } else {
        sphere_hit(a, Vec3::unit_y());
    }

    if (!candidate.found) {
        return result;
    }

    result.hit = true;
    result.distance = candidate.distance;
    result.point = candidate.point;
    result.normal = candidate.normal;
    if (dot(result.normal, direction) > 0.0f) {
        result.normal = -result.normal;
    }
    return result;
}

HitValidator::HitValidator(RewindPolicy policy) : policy_(policy) {}

void HitValidator::note(const HitValidation& result) {
    ++metrics_.requests;
    if (result.hit) {
        ++metrics_.hits;
    } else {
        ++metrics_.misses;
    }
    if (result.reject != HitRejectReason::None) {
        ++metrics_.rejected;
    }
    metrics_.shooter_skips += result.shooter_skips;
    if (result.clamped_by_policy) {
        ++metrics_.policy_clamps;
    }
    if (result.clamped_by_history) {
        ++metrics_.history_clamps;
    }
    if (result.interpolated) {
        ++metrics_.interpolated_samples;
    }
    metrics_.total_rewind_seconds += result.rewind_seconds;
    metrics_.max_rewind_seconds = std::max(metrics_.max_rewind_seconds, result.rewind_seconds);
    if (result.claim_checked) {
        ++metrics_.claim_checks;
        if (result.claim_accepted) {
            ++metrics_.claims_accepted;
        } else {
            ++metrics_.claims_rejected;
        }
        metrics_.max_claim_error_meters =
            std::max(metrics_.max_claim_error_meters, result.claim_error_meters);
    }
}

HitValidation HitValidator::validate(const IRewindHistory& history, const HitscanRequest& request,
                                     const HitClaim* claim) {
    HitValidation result{};
    result.reject = HitRejectReason::None;

    if (!finite(request.origin) || !finite(request.direction) || !std::isfinite(request.max_distance) ||
        request.max_distance <= 0.0f || !std::isfinite(request.server_time) ||
        !std::isfinite(request.rtt_seconds) || request.rtt_seconds < 0.0) {
        result.reject = HitRejectReason::InvalidRay;
        note(result);
        return result;
    }

    const f64 rtt = std::min(request.rtt_seconds, policy_.max_rtt_seconds);
    const RewindTargetTime target = compute_rewind_time(policy_, request.server_time, rtt);
    result.requested_time = target.requested_time;
    result.rewound_time = target.target_time;
    result.rewind_seconds = target.rewind_seconds;
    result.clamped_by_policy = target.clamped_by_policy;

    Array<PlayerId> ids;
    if (!history.player_ids(ids)) {
        result.reject = HitRejectReason::NoTargets;
        note(result);
        return result;
    }
    std::sort(ids.begin(), ids.end());

    Ray ray{request.origin, normalize(request.direction), request.max_distance};
    f32 best_distance = std::numeric_limits<f32>::max();
    f32 best_radius = 0.0f;
    CapsuleRayHit best{};
    RewindSample best_sample{};

    for (const PlayerId id : ids) {
        if (id == request.shooter) {
            ++result.shooter_skips;
            continue;
        }
        ++result.targets_considered;

        RewindSample sample{};
        if (!history.sample(id, target.target_time, sample) || sample.clamped) {
            // The ring did not reach the requested server time. Rewinding to
            // the oldest sample would validate against a stale pose, so skip
            // this target instead of accepting a hit.
            ++metrics_.missing_history;
            continue;
        }
        ++result.targets_with_history;
        if (!sample.capsule.alive) {
            continue;
        }

        const CapsuleRayHit hit = raycast_capsule(ray, sample.capsule);
        if (!hit.hit) {
            continue;
        }
        if (!best.hit || hit.distance < best_distance - 1.0e-5f) {
            best = hit;
            best_distance = hit.distance;
            best_sample = sample;
            result.target = id;
            best_radius = sample.capsule.radius;
        }
    }

    if (result.targets_with_history == 0) {
        // ShooterOnly means there was no non-shooter candidate at all. A
        // candidate that exists but has no sample inside the window is a
        // history miss, not a shooter-only session.
        result.reject = result.targets_considered == 0 && result.shooter_skips > 0
                            ? HitRejectReason::ShooterOnly
                            : HitRejectReason::NoHistory;
        note(result);
        return result;
    }

    if (!best.hit) {
        result.rewound_tick = best_sample.tick;
        if (claim != nullptr) {
            result.claim_checked = true;
            result.claim_error_meters = std::numeric_limits<f64>::max();
        }
        note(result);
        return result;
    }

    result.hit = true;
    result.point = best.point;
    result.normal = best.normal;
    result.distance = best.distance;
    result.rewound_tick = best_sample.tick;
    result.rewound_time = best_sample.time;
    result.clamped_by_history = best_sample.clamped;
    result.interpolated = best_sample.interpolated;
    if (best_sample.clamped) {
        result.rewind_seconds = request.server_time - best_sample.time;
    }

    if (claim != nullptr) {
        result.claim_checked = true;
        if (claim->target == result.target && finite(claim->point)) {
            const Vec3 direction = normalize(request.direction);
            const Vec3 offset = claim->point - request.origin;
            const f32 projection = dot(offset, direction);
            if (projection >= 0.0f && projection <= request.max_distance) {
                const Vec3 perpendicular = offset - direction * projection;
                result.claim_error_meters = length(perpendicular);
                result.claim_accepted = result.claim_error_meters <=
                                        static_cast<f64>(best_radius) + policy_.max_claim_error_meters;
            } else {
                result.claim_error_meters = std::numeric_limits<f64>::max();
            }
        } else {
            result.claim_error_meters = std::numeric_limits<f64>::max();
        }
    }

    note(result);
    return result;
}

} // namespace whale::net
