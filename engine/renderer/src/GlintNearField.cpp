// Near-field radiosity gather, CPU reference (lane B stage 2).
//
// Mirrors the gather in shaders/glsl/glint_surface_bounce2.comp. Device-free on purpose: the tap ring,
// the coverage rule and the replace-not-add blend are the parts worth testing, and none of them need
// a Vulkan device.

#include "whale/renderer/GlintNearField.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

constexpr f32 kPi = 3.14159265358979323846f;

[[nodiscard]] bool finite_rgb(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] Vec3 normalized_or(const Vec3& value, const Vec3& fallback) {
    const f32 length = std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z);
    if (!std::isfinite(length) || length <= 1.0e-6f) {
        return fallback;
    }
    return Vec3{value.x / length, value.y / length, value.z / length};
}

} // namespace

void glint_near_field_taps(const Vec3& normal, std::span<GlintNearFieldTap> out) {
    if (out.empty()) {
        return;
    }
    const Vec3 n = normalized_or(normal, Vec3{0.0f, 1.0f, 0.0f});
    // Any tangent works: the ring is rotationally symmetric, so no frame is preferred and the taps
    // stay identical frame to frame even when the normal barely changes.
    const Vec3 helper = std::abs(n.y) < 0.9f ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
    const Vec3 tangent = normalized_or(cross(helper, n), Vec3{1.0f, 0.0f, 0.0f});
    const Vec3 bitangent = cross(n, tangent);

    f32 total = 0.0f;
    for (usize index = 0; index < out.size(); ++index) {
        // Stratified azimuth, two rings, cosine-power polar angle. The innermost ring is biased
        // towards the normal because that is where a near-field gather carries most of the energy.
        const f32 fraction = static_cast<f32>(index) / static_cast<f32>(out.size());
        const f32 azimuth = 2.0f * kPi * fraction;
        const f32 ring = (index % 2u) == 0u ? 0.35f : 0.75f;
        f32 cos_theta = 1.0f - ring * ring;
        cos_theta = std::clamp(cos_theta, 1.0e-3f, 1.0f);
        const f32 sin_theta = std::sqrt(std::max(0.0f, 1.0f - cos_theta * cos_theta));
        const Vec3 direction = normalized_or(
            Vec3{n.x * cos_theta + (tangent.x * std::cos(azimuth) + bitangent.x * std::sin(azimuth)) * sin_theta,
                 n.y * cos_theta + (tangent.y * std::cos(azimuth) + bitangent.y * std::sin(azimuth)) * sin_theta,
                 n.z * cos_theta + (tangent.z * std::cos(azimuth) + bitangent.z * std::sin(azimuth)) * sin_theta},
            n);
        GlintNearFieldTap& tap = out[index];
        tap.direction = direction;
        tap.cosine = std::clamp(direction.x * n.x + direction.y * n.y + direction.z * n.z, 0.0f, 1.0f);
        tap.weight = tap.cosine;
        total += tap.weight;
    }
    if (total <= 0.0f) {
        // A degenerate frame (every tap perpendicular to the normal) still has to produce weights
        // that sum to one, otherwise the coverage below would read zero for a valid gather.
        const f32 share = 1.0f / static_cast<f32>(out.size());
        for (GlintNearFieldTap& tap : out) {
            tap.direction = n;
            tap.cosine = 1.0f;
            tap.weight = share;
        }
        return;
    }
    for (GlintNearFieldTap& tap : out) {
        tap.weight /= total;
    }
}

bool glint_near_field_tap_on_screen(f32 u, f32 v) {
    if (!std::isfinite(u) || !std::isfinite(v)) {
        return false;
    }
    // A small inset keeps a bilinear tap away from the clamped border.
    constexpr f32 inset = 1.0e-3f;
    return u >= inset && u <= 1.0f - inset && v >= inset && v <= 1.0f - inset;
}

bool glint_near_field_tap_visible(f32 centre_depth, f32 tap_depth, f32 tolerance) {
    // A non-positive or broken tolerance disables the test: the gather keeps the pre-stage-3
    // behaviour, which is what the flag-off frame hashes depend on.
    if (!std::isfinite(tolerance) || !(tolerance > 0.0f)) {
        return true;
    }
    // An unusable centre depth has no reference, exactly like `ray_depth < 0.0` in
    // glint_sample_surface: every tap is accepted and coverage alone decides the blend.
    if (!std::isfinite(centre_depth) || centre_depth > kGlintNearFieldMaxDepth) {
        return true;
    }
    // A tap without a decoded surface depth is background: it can never light the centre texel.
    if (!std::isfinite(tap_depth) || tap_depth > kGlintNearFieldMaxDepth) {
        return false;
    }
    return std::abs(tap_depth - centre_depth) < tolerance;
}

bool glint_near_field_segment_occluded(const Vec3& centre_point, const Vec3& tap_point,
                                       const Vec3& plane_normal, f32 bias,
                                       std::span<const Vec3> box_min,
                                       std::span<const Vec3> box_max) {
    // Stage 3.1 ray layer, mirrored statement for statement by glint_near_field_ray_blocked() in
    // glint_surface_bounce2.comp on top of the scene traverser's box test: lift both endpoints along
    // the card plane normal, drop degenerate and non-finite segments, then run the slab test with
    // the traverser's two entry epsilons - glint_box_intersect ignores a grazing entry at or below
    // 1e-5 (an origin resting on a face is not an occluder) and glint_scene_occluded ignores an
    // entry at or below 1e-4 along the ray.
    constexpr f32 kGrazingEntryEpsilon = 1.0e-5f;
    constexpr f32 kEntryDistanceEpsilon = 1.0e-4f;
    if (!finite_rgb(centre_point) || !finite_rgb(tap_point) || !finite_rgb(plane_normal) ||
        !std::isfinite(bias) || box_min.size() != box_max.size()) {
        return false;
    }
    const Vec3 origin{centre_point.x + plane_normal.x * bias, centre_point.y + plane_normal.y * bias,
                      centre_point.z + plane_normal.z * bias};
    const Vec3 target{tap_point.x + plane_normal.x * bias, tap_point.y + plane_normal.y * bias,
                      tap_point.z + plane_normal.z * bias};
    const Vec3 delta{target.x - origin.x, target.y - origin.y, target.z - origin.z};
    const f32 distance = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
    if (!std::isfinite(distance) || !(distance > kEntryDistanceEpsilon)) {
        return false;
    }
    const Vec3 direction{delta.x / distance, delta.y / distance, delta.z / distance};
    const f32 o[3] = {origin.x, origin.y, origin.z};
    const f32 d[3] = {direction.x, direction.y, direction.z};
    for (usize index = 0; index < box_min.size(); ++index) {
        const Vec3& lo = box_min[index];
        const Vec3& hi = box_max[index];
        const f32 l[3] = {lo.x, lo.y, lo.z};
        const f32 h[3] = {hi.x, hi.y, hi.z};
        f32 t_min = 0.0f;
        f32 t_max = distance;
        int axis = -1;
        bool hit = true;
        for (int i = 0; i < 3; ++i) {
            if (std::abs(d[i]) < 1.0e-8f) {
                // Parallel to this axis: the segment must start inside the slab or it misses.
                if (o[i] < l[i] || o[i] > h[i]) {
                    hit = false;
                    break;
                }
                continue;
            }
            const f32 inverse = 1.0f / d[i];
            f32 t0 = (l[i] - o[i]) * inverse;
            f32 t1 = (h[i] - o[i]) * inverse;
            if (t0 > t1) {
                std::swap(t0, t1);
            }
            if (t0 > t_min) {
                t_min = t0;
                axis = i;
            }
            t_max = std::min(t_max, t1);
            if (t_min > t_max) {
                hit = false;
                break;
            }
        }
        // An entry the segment survives to (t_min past the far endpoint) and one starting inside the
        // box (no axis constrained the slab range) are both non-occluders, exactly as on the shader.
        if (hit && axis >= 0 && t_min > kGrazingEntryEpsilon && t_min > kEntryDistanceEpsilon) {
            return true;
        }
    }
    return false;
}

f32 glint_near_field_coverage(f32 kept_weight, f32 total_weight) {
    if (!std::isfinite(kept_weight) || !std::isfinite(total_weight) || !(total_weight > 0.0f)) {
        return 0.0f;
    }
    if (!(kept_weight > 0.0f)) {
        return 0.0f;
    }
    return std::clamp(kept_weight / total_weight, 0.0f, 1.0f);
}

f32 glint_clamp_near_field_radius(f32 radius) {
    if (!std::isfinite(radius)) {
        return kGlintNearFieldDefaultRadius;
    }
    return std::clamp(radius, kGlintNearFieldMinRadius, kGlintNearFieldMaxRadius);
}

f32 glint_clamp_near_field_strength(f32 strength) {
    if (!std::isfinite(strength)) {
        return kGlintNearFieldDefaultStrength;
    }
    return std::clamp(strength, 0.0f, 1.0f);
}

Vec3 glint_near_field_band(const Vec3& probe, const Vec3& near, f32 band) {
    const f32 width = std::clamp(std::isfinite(band) ? band : 0.0f, 0.0f, 1.0f);
    if (!finite_rgb(near)) {
        // A corrupt gather cannot be banded: keep the probe value, which the blend already treats as
        // the fallback for a non-finite sample.
        return probe;
    }
    if (!finite_rgb(probe)) {
        return near;
    }
    const auto within = [width](f32 base, f32 value) {
        const f32 magnitude = std::abs(base);
        // A probe value at zero has no relative band, so the gather cannot move it at all. That is the
        // safe reading: an unlit texel stays unlit until the probe field itself reports light.
        if (!(magnitude > 0.0f)) {
            return 0.0f;
        }
        return std::clamp(value, base * (1.0f - width), base * (1.0f + width));
    };
    return Vec3{within(probe.x, near.x), within(probe.y, near.y), within(probe.z, near.z)};
}

Vec3 glint_near_field_blend(const Vec3& probe, const Vec3& near, f32 coverage, f32 strength) {
    const f32 share = std::clamp(coverage, 0.0f, 1.0f) *
                      std::clamp(std::isfinite(strength) ? strength : 0.0f, 0.0f, 1.0f);
    if (!(share > 0.0f)) {
        return finite_rgb(probe) ? probe : Vec3{};
    }
    if (!finite_rgb(near)) {
        return finite_rgb(probe) ? probe : Vec3{};
    }
    if (!finite_rgb(probe)) {
        return near;
    }
    // Replacing keeps the total incoming radiance the same estimator: the gather takes over `share`
    // of the probe term instead of being added on top of it.
    return Vec3{probe.x + share * (near.x - probe.x), probe.y + share * (near.y - probe.y),
                probe.z + share * (near.z - probe.z)};
}

} // namespace whale::renderer
