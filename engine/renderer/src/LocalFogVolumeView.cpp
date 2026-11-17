#include "LocalFogVolumeInternal.h"
#include "whale/renderer/LocalFogVolume.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace whale::renderer::local_fog {
namespace {

[[nodiscard]] Plane make_plane(Vec3 normal, Vec3 point) {
    Plane plane;
    normal = normalize(normal);
    if (length_squared(normal) < 0.5f) {
        return plane;
    }
    plane.normal = normal;
    plane.distance = dot(normal, point);
    return plane;
}

} // namespace

std::array<Plane, 5> tile_planes(const ViewCamera& camera, u32 tile_x, u32 tile_y, u32 viewport_width,
                                 u32 viewport_height, u32 tile_pixel_size) {
    std::array<Plane, 5> planes{};
    const u32 width = std::max(viewport_width, 1u);
    const u32 height = std::max(viewport_height, 1u);
    const u32 tile = std::max(tile_pixel_size, 1u);
    const u32 pixel_x0 = std::min(tile_x * tile, width);
    const u32 pixel_x1 = std::min(pixel_x0 + tile, width);
    const u32 pixel_y0 = std::min(tile_y * tile, height);
    const u32 pixel_y1 = std::min(pixel_y0 + tile, height);

    const f32 ndc_x0 = 2.0f * static_cast<f32>(pixel_x0) / static_cast<f32>(width) - 1.0f;
    const f32 ndc_x1 = 2.0f * static_cast<f32>(pixel_x1) / static_cast<f32>(width) - 1.0f;
    const f32 ndc_y0 = 1.0f - 2.0f * static_cast<f32>(pixel_y0) / static_cast<f32>(height);
    const f32 ndc_y1 = 1.0f - 2.0f * static_cast<f32>(pixel_y1) / static_cast<f32>(height);

    const auto direction = [&](f32 x, f32 y) {
        return normalize(camera.forward + camera.right * x + camera.up * y);
    };

    // Inward normals. Each side plane passes through the camera; the near plane sits at
    // `near_plane` along the forward axis.
    planes[0] = make_plane(cross(direction(ndc_x0, ndc_y0), camera.up), camera.position);
    planes[1] = make_plane(cross(camera.up, direction(ndc_x1, ndc_y0)), camera.position);
    planes[2] = make_plane(cross(camera.right, direction(ndc_x0, ndc_y1)), camera.position);
    planes[3] = make_plane(cross(direction(ndc_x0, ndc_y0), camera.right), camera.position);
    const Vec3 forward = normalize(camera.forward);
    if (length_squared(forward) > 0.5f) {
        planes[4].normal = forward;
        planes[4].distance = dot(forward, camera.position) + std::max(camera.near_plane, 0.0f);
    }
    return planes;
}

bool sphere_visible(const Plane* planes, usize plane_count, Vec3 center, f32 radius) {
    if (planes == nullptr) {
        return true;
    }
    const f32 extent = std::max(radius, 0.0f);
    for (usize i = 0; i < plane_count; ++i) {
        if (length_squared(planes[i].normal) < 0.5f) {
            continue; // disabled plane
        }
        if (dot(planes[i].normal, center) - planes[i].distance < -extent) {
            return false;
        }
    }
    return true;
}

void build_view(const Volume* volumes, usize count, const ViewCamera& camera, u32 viewport_width,
                u32 viewport_height, u32 tile_pixel_size, u32 max_per_tile, View& out) {
    build_view(volumes, count, camera, viewport_width, viewport_height, tile_pixel_size, max_per_tile,
               capacity_config(), out);
}

void build_view(const Volume* volumes, usize count, const ViewCamera& camera, u32 viewport_width,
                u32 viewport_height, u32 tile_pixel_size, u32 max_per_tile, const CapacityConfig& config,
                View& out) {
    out = View{};
    if (volumes == nullptr || count == 0) {
        return;
    }

    const CapacityConfig cfg = detail::sanitize_capacity(config);
    const u32 per_tile = std::clamp(max_per_tile, 1u, cfg.max_per_tile);
    out.max_per_tile = per_tile;

    // Volumes past the view capacity are dropped up front and counted. The default cap (16)
    // makes this the same input window as v1; the opt-in cap raises it to 256.
    const usize input_count = std::min(count, static_cast<usize>(cfg.max_volumes));
    out.dropped_total = static_cast<u32>(
        std::min(count - input_count, static_cast<usize>(std::numeric_limits<u32>::max())));

    std::array<detail::SortEntry, kHighCapacityMaxVolumes> entries{};
    usize valid_count = 0;
    for (usize i = 0; i < input_count; ++i) {
        if (!valid(volumes[i])) {
            continue;
        }
        entries[valid_count].key = detail::make_sort_key(volumes[i], camera.position, i);
        entries[valid_count].index = i;
        ++valid_count;
    }
    if (valid_count == 0) {
        return;
    }

    std::stable_sort(entries.begin(), entries.begin() + valid_count,
                     [](const detail::SortEntry& a, const detail::SortEntry& b) { return a.key > b.key; });


    // the view capacity and bounds each tile list separately.
    const usize keep = cfg.cap_records_to_per_tile ? std::min(valid_count, static_cast<usize>(per_tile))
                                                   : valid_count;
    const usize discard = valid_count - keep;
    out.dropped_per_tile = static_cast<u32>(discard);
    out.record_count = static_cast<u32>(keep);

    f32 depth_bound = std::numeric_limits<f32>::max();
    for (usize i = 0; i < keep; ++i) {
        const Volume& volume = volumes[entries[discard + i].index];
        out.records[i] = pack_record(volume);
        out.record_source[i] = static_cast<u32>(entries[discard + i].index);
        const f32 bound = std::max(volume.start_distance, distance_to_view(volume, camera) - volume.scale);
        depth_bound = std::min(depth_bound, bound);
    }
    out.depth_bound_start = depth_bound;

    const u32 width = std::max(viewport_width, 1u);
    const u32 height = std::max(viewport_height, 1u);
    u32 tile = std::clamp(tile_pixel_size, 8u, 512u);
    u32 tiles_x = (width + tile - 1u) / tile;
    u32 tiles_y = (height + tile - 1u) / tile;
    if (static_cast<u64>(tiles_x) * static_cast<u64>(tiles_y) > cfg.max_tiles) {
        // One tile keeps every volume visible; the shader clamps both tile coordinates to zero.
        tiles_x = 1;
        tiles_y = 1;
        tile = std::max(width, height);
    }
    out.tiles_x = tiles_x;
    out.tiles_y = tiles_y;
    out.tile_pixel_size = tile;

    // tile grid <= max_tiles (512) and stride <= 1 + kHighCapacityMaxPerTile (33), so every
    // write stays inside TileListBuffer::storage_size().
    const u32 stride = 1u + per_tile;
    for (u32 tile_y = 0; tile_y < tiles_y; ++tile_y) {
        for (u32 tile_x = 0; tile_x < tiles_x; ++tile_x) {
            const u32 base = (tile_y * tiles_x + tile_x) * stride;
            if (static_cast<usize>(base) + stride > out.tiles.storage_size()) {
                continue; // defensive: storage bounds always cover the clamped grid
            }
            const auto planes = tile_planes(camera, tile_x, tile_y, width, height, tile);
            u32 visible = 0;
            for (u32 i = 0; i < out.record_count; ++i) {
                const Volume& volume = volumes[entries[discard + i].index];
                // A volume the camera is inside must never be dropped by the tile's near plane: its
                // centre sits closer to the eye than the near plane, so the plane test culls a volume
                // the camera is standing in and the fog vanishes as you walk into it. The reference

                // sphere crosses the near plane, for exactly this reason - "the sphere is always culled
                // even though the camera may still be inside the volume".
                if (distance(volume.center, camera.position) > volume.scale &&
                    !sphere_visible(planes.data(), planes.size(), volume.center, volume.scale)) {
                    continue;
                }
                if (visible >= per_tile) {
                    // Tile overflow: the extra visible volume is discarded and counted.
                    ++out.dropped_tile_entries;
                    continue;
                }
                out.tiles[base + 1u + visible] = i;
                ++visible;
            }
            out.tiles[base] = visible;
        }
    }
}

} // namespace whale::renderer::local_fog
