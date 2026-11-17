#include "whale/math/ShadowCascade.h"

#include <algorithm>
#include <cmath>

namespace whale {
namespace {

[[nodiscard]] f32 half_width(f32 distance, f32 tan_half_fov_y, f32 aspect) {
    return distance * tan_half_fov_y * aspect;
}

[[nodiscard]] f32 half_height(f32 distance, f32 tan_half_fov_y) {
    return distance * tan_half_fov_y;
}

// Eight corners of the camera sub-frustum between split_near and split_far.
void frustum_corners(const ShadowCameraView& camera, f32 split_near, f32 split_far, Vec3 (&corners)[8]) {
    const Vec3 forward = normalize(camera.forward);
    const Vec3 right = normalize(camera.right);
    const Vec3 up = normalize(camera.up);
    const f32 aspect = camera.aspect > 0.0f ? camera.aspect : 1.0f;
    const f32 near_w = half_width(split_near, camera.tan_half_fov_y, aspect);
    const f32 near_h = half_height(split_near, camera.tan_half_fov_y);
    const f32 far_w = half_width(split_far, camera.tan_half_fov_y, aspect);
    const f32 far_h = half_height(split_far, camera.tan_half_fov_y);

    usize index = 0;
    for (const f32 distance : {split_near, split_far}) {
        const f32 w = distance == split_near ? near_w : far_w;
        const f32 h = distance == split_near ? near_h : far_h;
        const Vec3 center = camera.position + forward * distance;
        corners[index++] = center - right * w - up * h;
        corners[index++] = center + right * w - up * h;
        corners[index++] = center - right * w + up * h;
        corners[index++] = center + right * w + up * h;
    }
}

[[nodiscard]] f32 snap_to_texel(f32 value, f32 texel) {
    return std::round(value / texel) * texel;
}

} // namespace

Vec3 stable_up(const Vec3& light_direction) {
    const Vec3 direction = normalize(light_direction);
    const Vec3 axes[3] = {Vec3::unit_x(), Vec3::unit_y(), Vec3::unit_z()};
    usize best = 0;
    f32 best_alignment = std::fabs(dot(direction, axes[0]));
    for (usize index = 1; index < 3; ++index) {
        const f32 alignment = std::fabs(dot(direction, axes[index]));
        if (alignment < best_alignment) {
            best_alignment = alignment;
            best = index;
        }
    }
    Vec3 up = axes[best] - direction * dot(axes[best], direction);
    if (length_squared(up) < 1.0e-8f) {
        up = Vec3::unit_z() - direction * dot(Vec3::unit_z(), direction);
    }
    return normalize(up);
}

std::vector<f32> compute_cascade_splits(const ShadowSettings& settings, f32 camera_near, f32 camera_far) {
    const u32 count = std::clamp(settings.cascade_count, 1u, kMaxShadowCascades);
    const f32 near_plane = std::max(camera_near, 1.0e-4f);
    const f32 far_plane = std::min({settings.max_distance, camera_far, 1.0e6f});

    std::vector<f32> splits(count + 1, near_plane);
    if (far_plane <= near_plane * 1.001f) {
        splits.back() = std::max(far_plane, near_plane * 1.001f);
        return splits;
    }

    const f32 lambda = std::clamp(settings.split_lambda, 0.0f, 1.0f);
    const f32 range = far_plane - near_plane;
    splits[0] = near_plane;
    f32 previous = near_plane;
    for (u32 index = 1; index <= count; ++index) {
        const f32 t = static_cast<f32>(index) / static_cast<f32>(count);
        const f32 log_t = (near_plane * std::pow(far_plane / near_plane, t) - near_plane) / range;
        f32 split = near_plane + range * lerp(t, log_t, lambda);
        // Enforce monotonicity for extreme lambdas and very close near/far planes.
        const f32 minimum_step = std::max((far_plane - near_plane) * 1.0e-4f, 1.0e-5f);
        split = std::max(split, previous + minimum_step);
        split = std::min(split, far_plane);
        splits[index] = split;
        previous = split;
    }
    splits[count] = far_plane;
    return splits;
}

std::vector<ShadowCascade> build_shadow_cascades(const ShadowCameraView& camera, const Vec3& light_direction,
                                                 const ShadowSettings& settings) {
    const u32 count = std::clamp(settings.cascade_count, 1u, kMaxShadowCascades);
    const f32 resolution = static_cast<f32>(std::max(settings.resolution, 1u));
    const f32 fade_fraction = std::clamp(settings.fade_fraction, 0.0f, 0.5f);

    const std::vector<f32> splits = compute_cascade_splits(settings, camera.near_plane, camera.far_plane);
    const Vec3 direction = normalize(light_direction);
    const Vec3 up = stable_up(direction);

    std::vector<ShadowCascade> cascades;
    cascades.reserve(count);

    for (u32 index = 0; index < count; ++index) {
        ShadowCascade cascade;
        cascade.split_near = splits[index];
        cascade.split_far = splits[index + 1];

        const f32 fade = fade_fraction * (cascade.split_far - cascade.split_near);
        cascade.fade_start = cascade.split_far - fade;

        // Overlap the next cascade backwards over the previous fade band so the cross-fade can
        // sample both maps across the whole transition.
        f32 fit_near = cascade.split_near;
        if (index > 0) {
            const f32 previous_fade = fade_fraction * (splits[index] - splits[index - 1]);
            fit_near = std::max(splits[index] - previous_fade, splits[index] * 0.5f);
        }
        const f32 fit_far = cascade.split_far;

        Vec3 corners[8];
        frustum_corners(camera, fit_near, fit_far, corners);

        const f32 aspect = camera.aspect > 0.0f ? camera.aspect : 1.0f;
        const f32 near_w = half_width(fit_near, camera.tan_half_fov_y, aspect);
        const f32 near_h = half_height(fit_near, camera.tan_half_fov_y);
        const f32 far_w = half_width(fit_far, camera.tan_half_fov_y, aspect);
        const f32 far_h = half_height(fit_far, camera.tan_half_fov_y);
        const f32 diagonal_near = near_w * near_w + near_h * near_h;
        const f32 diagonal_far = far_w * far_w + far_h * far_h;
        const f32 frustum_length = std::max(fit_far - fit_near, 1.0e-4f);
        const f32 offset = (diagonal_near - diagonal_far) / (2.0f * frustum_length) + frustum_length * 0.5f;
        const f32 center_distance = clamp(fit_far - offset, fit_near, fit_far);
        const Vec3 forward = normalize(camera.forward);
        const Vec3 center = camera.position + forward * center_distance;

        f32 radius = 1.0f;
        for (const Vec3& corner : corners) {
            radius = std::max(radius, length(corner - center));
        }

        // Quantize the ortho extent to whole texels so the projection scale never changes while
        // the camera stays within the same cascade.
        f32 texel = 2.0f * radius / resolution;
        radius = std::ceil(radius / texel - 1.0e-5f) * texel;
        radius = std::max(radius, 1.0f);
        texel = 2.0f * radius / resolution;

        // Snap the light-space XY origin to the texel grid. Z is intentionally left alone.
        const Mat4 light_rotation = Mat4::look_at_rh(Vec3::zero(), direction, up);
        const Vec3 light_center = light_rotation.transform_point(center);
        const Vec3 snapped_light_center{snap_to_texel(light_center.x, texel),
                                        snap_to_texel(light_center.y, texel), light_center.z};
        const Vec3 snapped_center = light_rotation.inverse().transform_point(snapped_light_center);

        cascade.view = Mat4::look_at_rh(snapped_center - direction * radius, snapped_center, up);
        const Mat4 projection = Mat4::ortho_rh_zo(-radius, radius, -radius, radius, 0.0f, 2.0f * radius);
        cascade.view_proj = projection * cascade.view;
        cascade.center = snapped_center;
        cascade.radius = radius;
        cascade.texel_world_size = texel;
        cascade.depth_range = 2.0f * radius;
        cascade.caster_bounds = AABB::from_center_extents(snapped_center, Vec3(radius, radius, radius));

        // Conservative caster volume: guard band in light XY and a full radius of Z slack so tall
        // objects just outside the receiver frustum still cast into it.
        const f32 guard = 2.0f * texel;
        const Mat4 cull_projection = Mat4::ortho_rh_zo(-radius - guard, radius + guard, -radius - guard,
                                                       radius + guard, -radius, 3.0f * radius);
        cascade.cull_frustum = Frustum::from_view_projection(cull_projection * cascade.view);

        cascades.push_back(cascade);
    }

    return cascades;
}

} // namespace whale
