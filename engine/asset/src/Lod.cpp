#include "whale/asset/Lod.h"

#include <algorithm>
#include <cmath>

namespace whale::asset {

f32 projection_scale(const Mat4& projection) {
    // Column-major: m[0] is P[0][0] (x), m[5] is P[1][1] (y).
    const f32 scale = std::max(0.5f * projection.m[0], 0.5f * projection.m[5]);
    return std::isfinite(scale) && scale > 0.0f ? scale : 0.0f;
}

f32 compute_screen_size(const Vec3& bounds_center, f32 sphere_radius, const Vec3& view_origin,
                        f32 projection_scale_value) {
    if (!std::isfinite(sphere_radius) || sphere_radius <= 0.0f ||
        !std::isfinite(projection_scale_value) || projection_scale_value <= 0.0f) {
        return 0.0f;
    }
    const Vec3 delta = bounds_center - view_origin;
    const f32 distance = std::sqrt(delta.x * delta.x + delta.y * delta.y + delta.z * delta.z);
    const f32 screen_radius = projection_scale_value * sphere_radius / std::max(1.0f, distance);
    return screen_radius * 2.0f;
}

f32 compute_screen_size(const Vec3& bounds_center, f32 sphere_radius, const Vec3& view_origin,
                        const Mat4& projection) {
    return compute_screen_size(bounds_center, sphere_radius, view_origin, projection_scale(projection));
}

f32 compute_draw_distance(f32 screen_size, f32 sphere_radius, f32 projection_scale_value) {
    if (!std::isfinite(screen_size) || screen_size <= 0.0f || !std::isfinite(sphere_radius) ||
        sphere_radius <= 0.0f || !std::isfinite(projection_scale_value) || projection_scale_value <= 0.0f) {
        return 0.0f;
    }
    return (projection_scale_value * sphere_radius) / std::max(1.0e-4f, screen_size * 0.5f);
}

f32 screen_size_for_distance(f32 distance, f32 sphere_radius, f32 projection_scale_value) {
    // A non-positive distance disables the threshold, and a value the caller
    // cannot interpret must not become one.
    if (!std::isfinite(distance) || distance < 0.0f || !std::isfinite(sphere_radius) ||
        sphere_radius <= 0.0f || !std::isfinite(projection_scale_value) ||
        projection_scale_value <= 0.0f) {
        return 0.0f;
    }
    if (distance == 0.0f) {
        return 0.0f;
    }
    // compute_screen_size with the viewer one radius further out than the
    // nearest point, so the measured gap is `distance` and not `distance + span`.
    const f32 measured = std::max(1.0f, distance + sphere_radius);
    return 2.0f * projection_scale_value * sphere_radius / measured;
}

f32 nearest_point_distance(f32 screen_size, f32 sphere_radius, f32 projection_scale_value) {
    if (!std::isfinite(screen_size) || screen_size <= 0.0f || !std::isfinite(sphere_radius) ||
        sphere_radius <= 0.0f || !std::isfinite(projection_scale_value) ||
        projection_scale_value <= 0.0f) {
        return 0.0f;
    }
    const f32 centre_distance =
        std::max(0.0f, (projection_scale_value * sphere_radius) / std::max(1.0e-4f, screen_size * 0.5f));
    return std::max(0.0f, centre_distance - sphere_radius);
}

f32 clamp_lod_screen_size(f32 screen_size) {
    if (!std::isfinite(screen_size)) {
        return kMinLodScreenSize;
    }
    return std::max(screen_size, kMinLodScreenSize);
}

u32 select_lod_level(std::span<const CookedMeshLod> lods, f32 screen_size) {
    if (lods.empty() || !std::isfinite(screen_size)) {
        return 0;
    }
    // Walk coarse-to-fine and return the first threshold the coverage is still
    // below; this is the highest level whose switch distance has been reached.
    for (usize level = lods.size(); level-- > 0;) {
        if (screen_size < lods[level].screen_size) {
            return static_cast<u32>(level);
        }
    }
    return 0;
}

u32 select_lod_level(const CookedMesh& mesh, f32 screen_size) {
    return select_lod_level(std::span<const CookedMeshLod>(mesh.lods), screen_size);
}

u32 select_lod_for_sphere(const CookedMesh& mesh, const Vec3& bounds_center, f32 sphere_radius,
                          const Vec3& view_origin, const Mat4& projection) {
    return select_lod_level(mesh, compute_screen_size(bounds_center, sphere_radius, view_origin, projection));
}

} // namespace whale::asset
