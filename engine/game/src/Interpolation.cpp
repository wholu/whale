#include "whale/game/Interpolation.h"

#include "whale/math/Math.h"

#include <algorithm>
#include <atomic>
#include <cmath>

namespace whale::game {
namespace {

// Process-wide switch. The three-argument interpolate_transform and every pure
// helper keep their v1 behavior when this is false; the atomic load itself has
// no observable effect on the rendered matrices.
std::atomic<bool>& scale_error_gate() noexcept {
    static std::atomic<bool> value{false};
    return value;
}

struct ScaleErrorCounters {
    std::atomic<u64> errors_started{0};
    std::atomic<u64> fades_kept{0};
    std::atomic<u64> negligible_skips{0};
    std::atomic<u64> snaps{0};
};

ScaleErrorCounters& scale_error_counters() noexcept {
    static ScaleErrorCounters value;
    return value;
}

// Last rotation whose basis had three usable columns. Used only while the gate
// is ON, so a column that fades to zero does not snap the rotation to identity.
// Unsynchronised process-wide state: the render path is single-threaded and
// `reset_scale_error_stats` clears it between test scenarios.
struct RotationCache {
    Quat value = Quat::identity();
    bool valid = false;
};

RotationCache& render_rotation_cache() noexcept {
    static RotationCache value;
    return value;
}

[[nodiscard]] f32 max_axis_abs(const Vec3& value) noexcept {
    return std::max({std::fabs(value.x), std::fabs(value.y), std::fabs(value.z)});
}

[[nodiscard]] f32 clamp_alpha(f32 alpha) noexcept {
    if (!std::isfinite(alpha)) {
        return 1.0f;
    }
    return std::clamp(alpha, 0.0f, 1.0f);
}

[[nodiscard]] f32 wrap_angle(f32 angle) noexcept {
    if (!std::isfinite(angle)) {
        return 0.0f;
    }
    // std::remainder folds in O(1). The previous subtract-loop took ~1e37
    // iterations for a large finite yaw (for example one loaded from a corrupt
    // save), hanging the game on the main thread.
    return static_cast<f32>(std::remainder(angle, kTwoPi));
}

[[nodiscard]] Vec3 matrix_translation(const Mat4& transform) noexcept {
    return {transform.m[12], transform.m[13], transform.m[14]};
}

// Shepperd's method. Expects a normalized RIGHT-HANDED basis; the caller flips
// one column when the incoming basis is mirrored (negative determinant).
[[nodiscard]] Quat quat_from_basis(const Vec3& x, const Vec3& y, const Vec3& z) noexcept {
    const f32 m00 = x.x;
    const f32 m11 = y.y;
    const f32 m22 = z.z;
    const f32 trace = m00 + m11 + m22;
    Quat result;
    if (trace > 0.0f) {
        const f32 s = std::sqrt(trace + 1.0f) * 2.0f;
        result.w = 0.25f * s;
        result.x = (y.z - z.y) / s;
        result.y = (z.x - x.z) / s;
        result.z = (x.y - y.x) / s;
    } else if (m00 > m11 && m00 > m22) {
        const f32 s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        result.w = (y.z - z.y) / s;
        result.x = 0.25f * s;
        result.y = (y.x + x.y) / s;
        result.z = (z.x + x.z) / s;
    } else if (m11 > m22) {
        const f32 s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        result.w = (z.x - x.z) / s;
        result.x = (y.x + x.y) / s;
        result.y = 0.25f * s;
        result.z = (z.y + y.z) / s;
    } else {
        const f32 s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        result.w = (x.y - y.x) / s;
        result.x = (z.x + x.z) / s;
        result.y = (z.y + y.z) / s;
        result.z = 0.25f * s;
    }
    return result.normalized();
}

} // namespace

void set_render_scale_error_smoothing_enabled(bool enabled) noexcept {
    scale_error_gate().store(enabled, std::memory_order_relaxed);
    if (!enabled) {
        // A gate-off caller must not inherit a live correction or rotation
        // fallback from an earlier gated episode.
        reset_scale_error_stats();
    }
}

bool render_scale_error_smoothing_enabled() noexcept {
    return scale_error_gate().load(std::memory_order_relaxed);
}

Vec3 matrix_scale(const Mat4& transform) noexcept {
    const Vec3 x{transform.m[0], transform.m[1], transform.m[2]};
    const Vec3 y{transform.m[4], transform.m[5], transform.m[6]};
    const Vec3 z{transform.m[8], transform.m[9], transform.m[10]};
    const Vec3 unsigned_scale{length(x), length(y), length(z)};
    if (!scale_error_gate().load(std::memory_order_relaxed)) {
        return unsigned_scale;
    }
    // A mirrored basis has negative volume. Negating the first axis keeps the
    // sign in the scale instead of losing it in the unsigned column lengths;
    // combined with the column flip in rotation_from_transform the matrix
    // recomposes exactly, including at the alpha-1 endpoint.
    if (unsigned_scale.x > kEpsilon && unsigned_scale.y > kEpsilon && unsigned_scale.z > kEpsilon &&
        dot(x, cross(y, z)) < 0.0f) {
        return {-unsigned_scale.x, unsigned_scale.y, unsigned_scale.z};
    }
    return unsigned_scale;
}

Mat4 compose_trs(const Vec3& position, const Quat& rotation, const Vec3& scale) noexcept {
    return Mat4::translation(position) * rotation.to_mat4() * Mat4::scale(scale);
}

ScaleErrorStats scale_error_stats() noexcept {
    const ScaleErrorCounters& counters = scale_error_counters();
    return {counters.errors_started.load(std::memory_order_relaxed),
            counters.fades_kept.load(std::memory_order_relaxed),
            counters.negligible_skips.load(std::memory_order_relaxed),
            counters.snaps.load(std::memory_order_relaxed)};
}

void reset_scale_error_stats() noexcept {
    ScaleErrorCounters& counters = scale_error_counters();
    counters.errors_started.store(0, std::memory_order_relaxed);
    counters.fades_kept.store(0, std::memory_order_relaxed);
    counters.negligible_skips.store(0, std::memory_order_relaxed);
    counters.snaps.store(0, std::memory_order_relaxed);
    RotationCache& cache = render_rotation_cache();
    cache = {};
}

f32 interpolation_alpha(f32 accumulator, f32 fixed_step) noexcept {
    if (!std::isfinite(accumulator) || !std::isfinite(fixed_step) || fixed_step <= 0.0f) {
        return 1.0f;
    }
    return std::clamp(accumulator / fixed_step, 0.0f, 1.0f);
}

f32 interpolate_angle(f32 previous, f32 current, f32 alpha) noexcept {
    if (!std::isfinite(previous) || !std::isfinite(current)) {
        return std::isfinite(current) ? wrap_angle(current) : 0.0f;
    }
    const f32 t = clamp_alpha(alpha);
    if (t <= 0.0f) {
        return wrap_angle(previous);
    }
    if (t >= 1.0f) {
        return wrap_angle(current);
    }
    // Take the short way around the seam (±pi).
    return wrap_angle(previous + wrap_angle(current - previous) * t);
}

namespace {

// Shared implementation. `explicit_fallback` is non-null for the per-instance
// overload; otherwise the process-wide rotation cache is the fallback.
[[nodiscard]] Quat decompose_rotation(const Mat4& transform, const Quat* explicit_fallback) noexcept {
    // Orthonormalize the basis before converting. With the gate OFF a zero
    // scale still collapses to the identity rather than producing NaNs; that
    // is the v1 behavior and must stay byte-identical.
    Vec3 x{transform.m[0], transform.m[1], transform.m[2]};
    Vec3 y{transform.m[4], transform.m[5], transform.m[6]};
    Vec3 z{transform.m[8], transform.m[9], transform.m[10]};
    const f32 length_x = length(x);
    const f32 length_y = length(y);
    const f32 length_z = length(z);
    const bool gated = scale_error_gate().load(std::memory_order_relaxed);
    if (length_x <= kEpsilon || length_y <= kEpsilon || length_z <= kEpsilon) {
        if (gated) {
            if (explicit_fallback != nullptr) {
                return explicit_fallback->normalized();
            }
            const RotationCache& cache = render_rotation_cache();
            if (cache.valid) {
                return cache.value;
            }
        }
        return Quat::identity();
    }
    x = x * (1.0f / length_x);
    y = y * (1.0f / length_y);
    z = z * (1.0f / length_z);
    if (gated && dot(x, cross(y, z)) < 0.0f) {
        // Recover a right-handed rotation basis from a mirrored matrix. The
        // matching sign lives in matrix_scale(), so the pair recomposes exactly.
        x = x * -1.0f;
    }

    // Shepperd's method: pick the largest diagonal term for stability.
    const Quat result = quat_from_basis(x, y, z);
    if (gated) {
        RotationCache& cache = render_rotation_cache();
        cache.value = result;
        cache.valid = true;
    }
    return result;
}

} // namespace

Quat rotation_from_transform(const Mat4& transform) noexcept {
    return decompose_rotation(transform, nullptr);
}

Quat rotation_from_transform(const Mat4& transform, const Quat& fallback) noexcept {
    if (!render_scale_error_smoothing_enabled()) {
        return decompose_rotation(transform, nullptr);
    }
    return decompose_rotation(transform, &fallback);
}

Mat4 interpolate_transform(const Mat4& previous, const Mat4& current, f32 alpha) noexcept {
    const f32 t = clamp_alpha(alpha);
    if (t <= 0.0f) {
        return previous;
    }
    if (t >= 1.0f) {
        return current;
    }
    const Vec3 previous_position = matrix_translation(previous);
    const Vec3 current_position = matrix_translation(current);
    const Vec3 previous_scale = matrix_scale(previous);
    const Vec3 current_scale = matrix_scale(current);
    const Vec3 position = previous_position + (current_position - previous_position) * t;
    const Vec3 scale = previous_scale + (current_scale - previous_scale) * t;
    const Quat rotation = Quat::slerp(rotation_from_transform(previous), rotation_from_transform(current), t);
    return compose_trs(position, rotation, scale);
}

Mat4 interpolate_transform(const Mat4& previous, const Mat4& current, f32 alpha,
                           ScaleErrorState& state) noexcept {
    const f32 t = clamp_alpha(alpha);
    if (!render_scale_error_smoothing_enabled()) {
        // v1 path. Do not write the state at all: a gated episode must not leak
        // into a later legacy render frame.
        return interpolate_transform(previous, current, t);
    }

    // Observe the simulated scale at this step. The first sighting compares
    // the two snapshots; later sightings compare against the scale the error
    // was measured against, so a new correction is detected even if the caller
    // re-renders the same snapshots several times.
    const Vec3 simulated_scale = matrix_scale(current);
    Vec3 correction{};
    if (!state.initialized) {
        correction = matrix_scale(previous) - simulated_scale;
        state.initialized = true;
    } else {
        correction = state.simulated_scale - simulated_scale;
    }
    // Always adopt this step's simulated scale, even when the correction is
    // zero; otherwise the next render frame would measure a false correction
    // against the state's initial zero vector.
    state.simulated_scale = simulated_scale;

    if (correction.x != 0.0f || correction.y != 0.0f || correction.z != 0.0f) {
        const f32 magnitude = max_axis_abs(correction);
        if (magnitude > kScaleErrorSnapThreshold) {
            // A large jump is published immediately: no fade, no follower.
            state.error = Vec3{};
            state.live = false;
            scale_error_counters().snaps.fetch_add(1, std::memory_order_relaxed);
        } else if (magnitude < kMinErrorScale) {
            scale_error_counters().negligible_skips.fetch_add(1, std::memory_order_relaxed);
            if (state.live) {
                // Below MinErrorScale the existing fade is still authoritative.
                scale_error_counters().fades_kept.fetch_add(1, std::memory_order_relaxed);
            }
        } else {
            // MinErrorScale also floors the keep-fade decision: once a fade is
            // live, a smaller correction must not restart it.
            const f32 keep_floor = std::max(kMinErrorScale, state.live ? max_axis_abs(state.error) : 0.0f);
            if (state.live && magnitude < keep_floor) {
                scale_error_counters().fades_kept.fetch_add(1, std::memory_order_relaxed);
            } else {
                state.error = correction;
                state.live = true;
                scale_error_counters().errors_started.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }

    // Order matters: the previous basis feeds this instance's fallback before
    // a current matrix with a collapsed column is decomposed.
    const Quat previous_rotation = rotation_from_transform(previous, state.last_rotation);
    const Quat current_rotation = rotation_from_transform(current, previous_rotation);
    state.last_rotation = previous_rotation;
    const Vec3 previous_position = matrix_translation(previous);
    const Vec3 current_position = matrix_translation(current);
    const Vec3 position = previous_position + (current_position - previous_position) * t;
    // Additive error: a correction to zero still fades s*(1-alpha) instead of
    // popping at the landing frame.
    const Vec3 scale = simulated_scale + (state.live ? state.error * (1.0f - t) : Vec3{});
    const Quat rotation = Quat::slerp(previous_rotation, current_rotation, t);
    state.world = compose_trs(position, rotation, scale);
    return state.world;
}

void scale_error_land(const Mat4* previous, const Mat4* current, const Mat4* target,
                      ScaleErrorState& state) noexcept {
    if (!render_scale_error_smoothing_enabled()) {
        return;
    }
    if (previous != nullptr || current != nullptr || target != nullptr) {
        // At least one source is still live; the correction is not landed yet.
        return;
    }
    state.error = Vec3{};
    state.simulated_scale = Vec3{};
    state.initialized = false;
    state.live = false;
    state.world = Mat4::identity();
    state.parent = nullptr;
    state.last_rotation = Quat::identity();
    scale_error_counters().snaps.fetch_add(1, std::memory_order_relaxed);
}

Mat4 compose_scale_error_chain(const Mat4& local, const ScaleErrorState* parent,
                               u32* out_depth) noexcept {
    if (out_depth != nullptr) {
        *out_depth = 0;
    }
    if (!render_scale_error_smoothing_enabled() || parent == nullptr) {
        return local;
    }
    Mat4 result = local;
    const ScaleErrorState* link = parent;
    u32 depth = 0;
    while (link != nullptr && depth < kMaxScaleErrorChainDepth) {
        // Link-by-link: every parent contributes its full world matrix, scale
        // included. There is no rigid-motion shortcut for a parent's scale.
        result = link->world * result;
        link = link->parent;
        ++depth;
    }
    if (out_depth != nullptr) {
        *out_depth = depth;
    }
    return result;
}

void TransformHistory::snap(const Mat4& transform) noexcept {
    previous = transform;
    current = transform;
    has_previous = true;
}

void TransformHistory::advance(const Mat4& transform) noexcept {
    if (!has_previous) {
        snap(transform);
        return;
    }
    previous = current;
    current = transform;
}

Mat4 TransformHistory::matrix(f32 alpha) const noexcept {
    if (!has_previous) {
        return current;
    }
    return interpolate_transform(previous, current, alpha);
}

void YawHistory::snap(const Vec3& feet_position, f32 yaw_radians) noexcept {
    previous_position = feet_position;
    position = feet_position;
    previous_yaw = wrap_angle(yaw_radians);
    yaw = previous_yaw;
    has_previous = true;
}

void YawHistory::advance(const Vec3& feet_position, f32 yaw_radians) noexcept {
    if (!has_previous) {
        snap(feet_position, yaw_radians);
        return;
    }
    previous_position = position;
    position = feet_position;
    previous_yaw = yaw;
    yaw = wrap_angle(yaw_radians);
}

Vec3 YawHistory::position_at(f32 alpha) const noexcept {
    if (!has_previous) {
        return position;
    }
    const f32 t = clamp_alpha(alpha);
    return previous_position + (position - previous_position) * t;
}

f32 YawHistory::yaw_at(f32 alpha) const noexcept {
    if (!has_previous) {
        return wrap_angle(yaw);
    }
    return interpolate_angle(previous_yaw, yaw, alpha);
}

Mat4 YawHistory::matrix_at(f32 alpha) const noexcept {
    return Mat4::translation(position_at(alpha)) * Mat4::rotation_y(yaw_at(alpha));
}

AABB interpolate_bounds(const AABB& previous, const AABB& current, f32 alpha) noexcept {
    if (!previous.is_valid()) {
        return current;
    }
    if (!current.is_valid()) {
        return previous;
    }
    const f32 t = clamp_alpha(alpha);
    if (t <= 0.0f) {
        return previous;
    }
    if (t >= 1.0f) {
        return current;
    }
    return AABB::from_min_max(previous.min + (current.min - previous.min) * t,
                              previous.max + (current.max - previous.max) * t);
}

} // namespace whale::game
