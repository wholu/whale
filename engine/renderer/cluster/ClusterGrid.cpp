#include "cluster/ClusterGrid.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace whale::renderer::cluster {
namespace {

constexpr f32 kMinViewDepth = 1.0e-4f;

// A tile-corner ray in view space, as two points on it.
struct ViewRay {
    Vec3 a;
    Vec3 b;
};

// Point of the ray whose view-space z is -distance (the camera looks down -Z). Falls back to the
// first point pushed to that depth when the ray runs parallel to the image plane.
Vec3 point_at_distance(const ViewRay& ray, f32 distance) {
    const f32 target_z = -distance;
    const f32 delta_z = ray.b.z - ray.a.z;
    if (std::fabs(delta_z) < 1.0e-12f) {
        return {ray.a.x, ray.a.y, target_z};
    }
    const f32 t = (target_z - ray.a.z) / delta_z;
    return ray.a + (ray.b - ray.a) * t;
}

u32 tile_of(f32 coordinate, u32 tiles, f32 render_size) {
    if (render_size <= 0.0f) {
        return 0;
    }
    const f32 scaled = coordinate * static_cast<f32>(tiles) / render_size;
    // A negative coordinate cannot be a fragment; GLSL uvec2() of it is undefined, so pick 0.
    const u32 tile = scaled > 0.0f ? static_cast<u32>(scaled) : 0u;
    return std::min(tile, tiles - 1u);
}

} // namespace

bool ClusterGridDesc::valid() const {
    return tiles_x > 0 && tiles_y > 0 && slices > 0 && render_width > 0 && render_height > 0 &&
           std::isfinite(near_plane) && near_plane > 0.0f && std::isfinite(max_distance) &&
           max_distance > near_plane && std::isfinite(last_slice_far_distance) &&
           last_slice_far_distance > max_distance;
}

SliceMapping make_slice_mapping(f32 near_plane, f32 max_distance, u32 slices) {
    const u32 slice_count = std::max(slices, 1u);
    SliceMapping mapping;
    mapping.near_distance = (std::isfinite(near_plane) && near_plane > 0.0f) ? near_plane : kDefaultNearPlane;
    mapping.max_distance = (std::isfinite(max_distance) && max_distance > mapping.near_distance * 2.0f)
                               ? max_distance
                               : std::max(kDefaultMaxDistance, mapping.near_distance * 2.0f);
    const f32 log_ratio = std::log(mapping.max_distance / mapping.near_distance);
    mapping.scale = static_cast<f32>(slice_count) / log_ratio;
    mapping.bias = -static_cast<f32>(slice_count) * std::log(mapping.near_distance) / log_ratio;
    return mapping;
}

f32 slice_start_distance(const SliceMapping& mapping, u32 slice, u32 slices) {
    if (slices == 0) {
        return mapping.near_distance;
    }
    const f32 exponent = static_cast<f32>(slice) / static_cast<f32>(slices);
    return mapping.near_distance * std::pow(mapping.max_distance / mapping.near_distance, exponent);
}

ClusterCoordinates find_cluster(const ClusterGridDesc& desc, const SliceMapping& mapping, f32 frag_x,
                                f32 frag_y, f32 view_depth) {
    ClusterCoordinates coordinates;
    coordinates.tile_x = tile_of(frag_x, desc.tiles_x, static_cast<f32>(desc.render_width));
    coordinates.tile_y = tile_of(frag_y, desc.tiles_y, static_cast<f32>(desc.render_height));

    f32 slice = 0.0f;
    if (std::isnan(view_depth)) {
        slice = 0.0f;
    } else if (view_depth > mapping.max_distance) {
        slice = static_cast<f32>(desc.slices);
    } else {
        slice = std::floor(std::log(std::max(view_depth, kMinViewDepth)) * mapping.scale + mapping.bias);
    }

    const f32 last_slice = static_cast<f32>(desc.slices - 1u);
    coordinates.slice = static_cast<u32>(std::clamp(slice, 0.0f, last_slice));
    return coordinates;
}

u32 cluster_index(const ClusterGridDesc& desc, const ClusterCoordinates& coordinates) {
    return coordinates.tile_x + coordinates.tile_y * desc.tiles_x +
           coordinates.slice * desc.tiles_x * desc.tiles_y;
}

void build_cluster_aabbs(const ClusterGridDesc& desc, const Mat4& projection,
                         std::span<ClusterAabb> out_aabbs) {
    WHALE_ASSERT(out_aabbs.size() >= desc.cluster_count(), "cluster AABB output is too small");
    if (!desc.valid() || out_aabbs.size() < desc.cluster_count()) {
        return;
    }

    const Mat4 inverse_projection = projection.inverse();

    // NDC -> view space. Depth 0 is the near plane and 1 the far plane of the engine's [0, 1]
    // reverse-free projection; both are finite, so the two points define the corner ray.
    const auto unproject = [&inverse_projection](f32 x, f32 y, f32 depth) {
        const Vec4 point = inverse_projection * Vec4(x, y, depth, 1.0f);
        if (std::fabs(point.w) < 1.0e-12f) {
            return point.xyz();
        }
        const f32 inverse_w = 1.0f / point.w;
        return Vec3{point.x * inverse_w, point.y * inverse_w, point.z * inverse_w};
    };

    std::vector<f32> boundaries(static_cast<usize>(desc.slices) + 1u, 0.0f);
    const SliceMapping mapping = make_slice_mapping(desc.near_plane, desc.max_distance, desc.slices);
    for (u32 slice = 0; slice < desc.slices; ++slice) {
        boundaries[slice] = slice_start_distance(mapping, slice, desc.slices);
    }
    boundaries[desc.slices] = desc.last_slice_far_distance;

    const f32 tile_width = 2.0f / static_cast<f32>(desc.tiles_x);
    const f32 tile_height = 2.0f / static_cast<f32>(desc.tiles_y);

    for (u32 tile_y = 0; tile_y < desc.tiles_y; ++tile_y) {
        // The renderer's forward pass uses a negative viewport height: NDC +Y is the top row and
        // gl_FragCoord.y grows downwards. Tile 0 is the top row, so its NDC band is [1-h, 1].
        const f32 y_top = 1.0f - tile_height * static_cast<f32>(tile_y);
        const f32 y_bottom = y_top - tile_height;

        for (u32 tile_x = 0; tile_x < desc.tiles_x; ++tile_x) {
            const f32 x_left = -1.0f + tile_width * static_cast<f32>(tile_x);
            const f32 x_right = x_left + tile_width;

            const std::array<Vec2, 4> corners = {
                Vec2{x_left, y_bottom},
                Vec2{x_right, y_bottom},
                Vec2{x_left, y_top},
                Vec2{x_right, y_top},
            };

            std::array<ViewRay, 4> rays{};
            for (usize corner = 0; corner < corners.size(); ++corner) {
                rays[corner] = {unproject(corners[corner].x, corners[corner].y, 0.0f),
                                unproject(corners[corner].x, corners[corner].y, 1.0f)};
            }

            for (u32 slice = 0; slice < desc.slices; ++slice) {
                Vec3 box_min(std::numeric_limits<f32>::max());
                Vec3 box_max(std::numeric_limits<f32>::lowest());

                for (const ViewRay& ray : rays) {
                    for (const f32 distance : {boundaries[slice], boundaries[slice + 1u]}) {
                        const Vec3 point = point_at_distance(ray, distance);
                        box_min.x = std::min(box_min.x, point.x);
                        box_min.y = std::min(box_min.y, point.y);
                        box_min.z = std::min(box_min.z, point.z);
                        box_max.x = std::max(box_max.x, point.x);
                        box_max.y = std::max(box_max.y, point.y);
                        box_max.z = std::max(box_max.z, point.z);
                    }
                }

                const u32 index = cluster_index(desc, ClusterCoordinates{tile_x, tile_y, slice});
                out_aabbs[index].min_point = Vec4(box_min, 0.0f);
                out_aabbs[index].max_point = Vec4(box_max, 0.0f);
            }
        }
    }
}

ClusterLight make_point_light(const Vec3& view_position, f32 range, const Vec3& color, f32 intensity,
                              u32 shadow_index, u32 ies_slot) {
    ClusterLight light;
    light.position_range = Vec4(view_position, range);
    light.direction_kind = Vec4(0.0f, 0.0f, 0.0f, static_cast<f32>(LightKind::Point));
    light.color_intensity = Vec4(color, intensity);
    light.spot = Vec4(1.0f, -1.0f, static_cast<f32>(shadow_index), static_cast<f32>(ies_slot));
    return light;
}

ClusterLight make_spot_light(const Vec3& view_position, const Vec3& view_direction, f32 range,
                             f32 inner_cone_radians, f32 outer_cone_radians, const Vec3& color, f32 intensity,
                             u32 shadow_index, u32 ies_slot) {
    ClusterLight light;
    const Vec3 direction = normalize(view_direction);
    light.position_range = Vec4(view_position, range);
    light.direction_kind = Vec4(direction, static_cast<f32>(LightKind::Spot));
    light.color_intensity = Vec4(color, intensity);
    light.spot = Vec4(std::cos(inner_cone_radians), std::cos(outer_cone_radians),
                      static_cast<f32>(shadow_index), static_cast<f32>(ies_slot));
    return light;
}

bool light_reaches_aabb(const ClusterLight& light, const ClusterAabb& aabb) {
    const f32 range = light.position_range.w;
    if (!(range > 0.0f)) {
        return false;
    }

    const Vec3 center{light.position_range.x, light.position_range.y, light.position_range.z};
    const Vec3 closest{std::clamp(center.x, aabb.min_point.x, aabb.max_point.x),
                       std::clamp(center.y, aabb.min_point.y, aabb.max_point.y),
                       std::clamp(center.z, aabb.min_point.z, aabb.max_point.z)};
    const Vec3 offset = center - closest;
    return dot(offset, offset) <= range * range;
}

ClusterGridUniforms build_cluster_uniforms(const ClusterGridDesc& desc, const SliceMapping& mapping,
                                           u32 light_count, u32 index_capacity, u32 max_lights_per_cluster) {
    ClusterGridUniforms uniforms;
    uniforms.grid = Vec4(static_cast<f32>(desc.tiles_x), static_cast<f32>(desc.tiles_y),
                         static_cast<f32>(desc.slices), static_cast<f32>(light_count));
    uniforms.viewport = Vec4(static_cast<f32>(desc.render_width), static_cast<f32>(desc.render_height),
                             mapping.scale, mapping.bias);
    uniforms.depth = Vec4(mapping.near_distance, mapping.max_distance, static_cast<f32>(index_capacity),
                          static_cast<f32>(max_lights_per_cluster));
    uniforms.counts = Vec4(static_cast<f32>(desc.cluster_count()), 0.0f, 0.0f, 0.0f);
    return uniforms;
}

void assign_lights_cpu(const ClusterGridDesc& desc, std::span<const ClusterAabb> aabbs,
                       std::span<const ClusterLight> lights, std::span<ClusterRange> ranges,
                       std::span<u32> indices, ClusterStats& stats, u32 max_lights_per_cluster) {
    const u32 cluster_count = desc.cluster_count();
    WHALE_ASSERT(aabbs.size() >= cluster_count, "cluster AABB span is too small");
    WHALE_ASSERT(ranges.size() >= cluster_count, "cluster range span is too small");

    stats = ClusterStats{};
    stats.cluster_count = cluster_count;
    if (aabbs.size() < cluster_count || ranges.size() < cluster_count) {
        return;
    }

    const u32 capacity = static_cast<u32>(indices.size());
    u32 cursor = 0;

    for (u32 cluster = 0; cluster < cluster_count; ++cluster) {
        const ClusterAabb& aabb = aabbs[cluster];

        u32 count = 0;
        for (usize light_index = 0; light_index < lights.size(); ++light_index) {
            if (light_reaches_aabb(lights[light_index], aabb)) {
                ++count;
            }
        }

        const u32 requested = std::min(count, max_lights_per_cluster);
        stats.light_index_count += requested;

        u32 stored = 0;
        if (requested > 0 && cursor < capacity) {
            stored = std::min(requested, capacity - cursor);
        }
        // The per-cluster cap and exhaustion of the shared list are both drops: the documented
        // contract counts every light that reached the cluster but was not written.
        stats.dropped_light_count += count - stored;

        const u32 offset = stored > 0 ? cursor : 0;
        u32 written = 0;
        for (usize light_index = 0; light_index < lights.size() && written < stored; ++light_index) {
            if (light_reaches_aabb(lights[light_index], aabb)) {
                indices[cursor + written] = static_cast<u32>(light_index);
                ++written;
            }
        }
        cursor += stored;
        stats.max_lights_per_cluster = std::max(stats.max_lights_per_cluster, written);

        ranges[cluster].offset = offset;
        ranges[cluster].count = written;
    }
}

bool verify_layout() {
    static_assert(sizeof(ClusterAabb) == 32, "ClusterAabb must match the std430 layout");
    static_assert(sizeof(ClusterLight) == 64, "ClusterLight must match the std430 layout");
    static_assert(sizeof(ClusterRange) == 8, "ClusterRange must match the std430 layout");
    static_assert(sizeof(ClusterStats) == 16, "ClusterStats must match the std430 layout");
    static_assert(sizeof(ClusterGridUniforms) == 64, "ClusterGridUniforms must match std140");

    static_assert(offsetof(ClusterAabb, min_point) == 0, "ClusterAabb::min_point offset");
    static_assert(offsetof(ClusterAabb, max_point) == 16, "ClusterAabb::max_point offset");
    static_assert(offsetof(ClusterLight, position_range) == 0, "ClusterLight::position_range offset");
    static_assert(offsetof(ClusterLight, direction_kind) == 16, "ClusterLight::direction_kind offset");
    static_assert(offsetof(ClusterLight, color_intensity) == 32, "ClusterLight::color_intensity offset");
    static_assert(offsetof(ClusterLight, spot) == 48, "ClusterLight::spot offset");
    static_assert(offsetof(ClusterRange, offset) == 0, "ClusterRange::offset offset");
    static_assert(offsetof(ClusterRange, count) == 4, "ClusterRange::count offset");
    static_assert(offsetof(ClusterGridUniforms, grid) == 0, "uniform grid offset");
    static_assert(offsetof(ClusterGridUniforms, viewport) == 16, "uniform viewport offset");
    static_assert(offsetof(ClusterGridUniforms, depth) == 32, "uniform depth offset");
    static_assert(offsetof(ClusterGridUniforms, counts) == 48, "uniform counts offset");
    return true;
}

} // namespace whale::renderer::cluster
