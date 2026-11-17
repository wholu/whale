// PlanarReflection.cpp - CPU contract for the planar-reflection lane.
//
// Split from PlanarReflectionPass.cpp by the module-layout split lane: this unit owns the
// camera/plane math and the receiver fades; the pass unit owns RHI resources.

#include "whale/renderer/PlanarReflection.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

constexpr f32 kDegreesToRadians = 3.14159265358979323846f / 180.0f;

[[nodiscard]] bool singular(const Mat4& matrix) {
    for (usize index = 0; index < 16; ++index) {
        if (matrix.m[index] != 0.0f) {
            return false;
        }
    }
    return true;
}

// Replaces the third projection row so the view-space plane becomes the near plane. The
// x/y/w rows are preserved, which keeps the captured UV identical to the main projection.
// The scale maps the far-plane corner opposite the clip plane to z = w (depth 1).
[[nodiscard]] bool install_oblique_clip_row(const Mat4& projection, const Vec4& view_plane,
                                            Mat4& out_projection) {
    const Mat4 inverse = projection.inverse();
    if (singular(inverse)) {
        return false;
    }

    const Vec4 clip_plane = inverse.transposed() * view_plane;
    const Vec4 corner{std::copysign(1.0f, clip_plane.x), std::copysign(1.0f, clip_plane.y),
                      1.0f, 1.0f};
    const Vec4 corner_view = inverse * corner;
    const f32 denominator = dot(view_plane, corner_view);
    if (!(std::fabs(denominator) > 1.0e-8f)) {
        return false;
    }

    const f32 scale = 1.0f / denominator;
    out_projection = projection;
    out_projection(2, 0) = scale * view_plane.x;
    out_projection(2, 1) = scale * view_plane.y;
    out_projection(2, 2) = scale * view_plane.z;
    out_projection(2, 3) = scale * view_plane.w;
    return true;
}

} // namespace

ReflectionPlane ReflectionPlane::from_point_normal(const Vec3& point, const Vec3& normal) {
    ReflectionPlane plane;
    const Vec3 unit = normalize(normal);
    if (length_squared(unit) <= 0.0f) {
        plane.distance = 0.0f;
        return plane;
    }
    plane.normal = unit;
    plane.distance = dot(unit, point);
    return plane;
}

bool ReflectionPlane::valid() const {
    if (!std::isfinite(normal.x) || !std::isfinite(normal.y) || !std::isfinite(normal.z) ||
        !std::isfinite(distance)) {
        return false;
    }
    return std::fabs(length_squared(normal) - 1.0f) <= 1.0e-3f;
}

f32 ReflectionPlane::signed_distance(const Vec3& point) const {
    return dot(normal, point) - distance;
}

Vec3 ReflectionPlane::reflect_point(const Vec3& point) const {
    return point - normal * (2.0f * signed_distance(point));
}

Vec3 ReflectionPlane::reflect_direction(const Vec3& direction) const {
    return direction - normal * (2.0f * dot(normal, direction));
}

Mat4 ReflectionPlane::mirror_matrix() const {
    const f32 nx = normal.x;
    const f32 ny = normal.y;
    const f32 nz = normal.z;

    Mat4 result = Mat4::identity();
    result.m[0] = 1.0f - 2.0f * nx * nx;
    result.m[4] = -2.0f * nx * ny;
    result.m[8] = -2.0f * nx * nz;
    result.m[12] = 2.0f * distance * nx;

    result.m[1] = -2.0f * ny * nx;
    result.m[5] = 1.0f - 2.0f * ny * ny;
    result.m[9] = -2.0f * ny * nz;
    result.m[13] = 2.0f * distance * ny;

    result.m[2] = -2.0f * nz * nx;
    result.m[6] = -2.0f * nz * ny;
    result.m[10] = 1.0f - 2.0f * nz * nz;
    result.m[14] = 2.0f * distance * nz;
    return result;
}

PlanarReflectionView build_planar_reflection_view(const PlanarReflectionCamera& camera,
                                                  const ReflectionPlane& plane) {
    PlanarReflectionView result;
    if (!plane.valid() || !(camera.near_plane > 0.0f) ||
        !(camera.far_plane > camera.near_plane)) {
        return result;
    }
    if (!(plane.signed_distance(camera.position) > 1.0e-3f)) {
        return result;
    }

    const Mat4 mirror = plane.mirror_matrix();
    // Column-vector convention (v' = M v): the world-space mirror must be applied before the
    // world-to-view transform, so it post-multiplies the view.
    result.view = camera.view * mirror;
    result.position = plane.reflect_point(camera.position);
    result.forward = normalize(plane.reflect_direction(camera.forward));
    result.up = normalize(plane.reflect_direction(camera.up));
    result.projection = camera.projection;

    const Mat4 inverse_view = result.view.inverse();
    if (singular(inverse_view)) {
        return result;
    }

    // The kept side is dot(n, p) - d >= 0 in world space. Plane coefficients transform to view
    // space with the inverse transpose of the world-to-view matrix.
    const Vec4 world_plane{plane.normal, -plane.distance};
    const Vec4 view_plane = inverse_view.transposed() * world_plane;
    result.oblique_clip = install_oblique_clip_row(camera.projection, view_plane, result.projection);
    result.valid = true;
    return result;
}

PlanarReflectionProjection project_into_reflection(const PlanarReflectionView& reflection,
                                                   const Vec3& world_position) {
    PlanarReflectionProjection result;
    if (!reflection.valid) {
        return result;
    }
    const Vec4 clip = reflection.view_projection() * Vec4(world_position, 1.0f);
    if (!(clip.w > 1.0e-6f)) {
        return result;
    }
    const f32 inverse_w = 1.0f / clip.w;
    result.uv = Vec2{clip.x * inverse_w * 0.5f + 0.5f, 0.5f - clip.y * inverse_w * 0.5f};
    result.depth = clip.z * inverse_w;
    result.valid = std::isfinite(result.uv.x) && std::isfinite(result.uv.y) &&
                   std::isfinite(result.depth);
    return result;
}

PlanarReflectionFade evaluate_planar_reflection_fade(const ReflectionPlane& plane,
                                                     const Vec3& position, const Vec3& normal,
                                                     f32 roughness,
                                                     const PlanarReflectionFadeSettings& settings) {
    PlanarReflectionFade result;

    const f32 span = std::max(settings.distance_end - settings.distance_start, 1.0e-3f);
    const f32 scale = 1.0f / span;
    const f32 offset = -settings.distance_start * scale;

    const f32 plane_distance = std::fabs(plane.signed_distance(position));
    result.distance = 1.0f - std::clamp(plane_distance * scale + offset, 0.0f, 1.0f);

    const Vec3 offset_from_origin = position - settings.origin;
    const Vec3 axis_x = normalize(settings.axis_x);
    const Vec3 axis_y = normalize(settings.axis_y);
    const f32 distance_x = std::fabs(dot(offset_from_origin, axis_x));
    const f32 distance_y = std::fabs(dot(offset_from_origin, axis_y));
    const f32 fade_x = std::clamp((settings.extent_x - distance_x) * scale, 0.0f, 1.0f);
    const f32 fade_y = std::clamp((settings.extent_y - distance_y) * scale, 0.0f, 1.0f);
    result.extent = fade_x * fade_y;

    const f32 start_degrees = std::clamp(settings.angle_start_degrees, 0.1f, 89.9f);
    const f32 end_degrees =
        std::clamp(settings.angle_end_degrees, start_degrees + 0.1f, 89.9f);
    const f32 cos_start = std::cos(start_degrees * kDegreesToRadians);
    const f32 cos_end = std::cos(end_degrees * kDegreesToRadians);
    const f32 range = 1.0f / std::max(cos_start - cos_end, 1.0e-3f);
    const Vec3 unit_normal = normalize(normal);
    result.angle = std::clamp(dot(plane.normal, unit_normal) * range - cos_end * range, 0.0f, 1.0f);

    result.roughness =
        1.0f - std::clamp((roughness - settings.roughness_start) * settings.roughness_rate,
                          0.0f, 1.0f);
    result.weight = result.distance * result.extent * result.angle * result.roughness;
    return result;
}

} // namespace whale::renderer
