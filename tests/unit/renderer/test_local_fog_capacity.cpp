
// 256-volume / 32-per-tile caps, overflow counters and culling parity for small scenes.


#include "test_framework.h"
#include "whale/renderer/LocalFogVolume.h"

#include <algorithm>
#include <cstring>
#include <vector>

using namespace whale;
using namespace whale::renderer;
using namespace whale::renderer::local_fog;

namespace {

constexpr u32 kLegacyMaxPerTile = 8u;
constexpr u32 kHighMaxPerTile = 32u;

Volume make_volume(Vec3 center, f32 radius = 0.4f) {
    Volume volume;
    volume.center = center;
    volume.scale = radius;
    volume.radial_extinction = 1.0f;
    return volume;
}

ViewCamera make_camera() {
    ViewCamera camera;
    camera.position = Vec3(0.0f, 0.0f, 0.0f);
    camera.forward = Vec3(0.0f, 0.0f, -1.0f);
    camera.right = Vec3(1.0f, 0.0f, 0.0f);
    camera.up = Vec3(0.0f, 1.0f, 0.0f);
    camera.near_plane = 0.1f;
    return camera;
}

std::vector<Volume> make_volumes(usize count) {
    std::vector<Volume> volumes;
    volumes.reserve(count);
    for (usize i = 0; i < count; ++i) {
        // A tight cluster in front of the camera: every volume is inside a single 64 px tile.
        const f32 x = static_cast<f32>(i % 16u) * 0.15f - 1.125f;
        const f32 y = static_cast<f32>(i / 16u % 16u) * 0.15f - 1.125f;
        const f32 z = -10.0f - static_cast<f32>(i / 256u);
        volumes.push_back(make_volume(Vec3(x, y, z), 0.2f));
    }
    return volumes;
}

u32 tile_count(const View& view, u32 tile_x, u32 tile_y) {
    const u32 base = (tile_y * view.tiles_x + tile_x) * (1u + view.max_per_tile);
    return view.tiles[base];
}

u32 tile_entry(const View& view, u32 tile_x, u32 tile_y, u32 slot) {
    const u32 base = (tile_y * view.tiles_x + tile_x) * (1u + view.max_per_tile);
    return view.tiles[base + 1u + slot];
}

// Restores the process-wide config even if a test case reports a failure early.
struct ConfigGuard {
    ConfigGuard() : saved(capacity_config()) {}
    ~ConfigGuard() { set_capacity_config(saved); }
    CapacityConfig saved;
};

} // namespace

TEST_CASE(local_fog_capacity_default_keeps_v1_limits) {
    CHECK(kMaxVolumes == 16u);
    CHECK(kMaxVolumesPerTile == 8u);
    CHECK(kMaxTiles == 512u);
    CHECK(kHighCapacityMaxVolumes == 256u);
    CHECK(kHighCapacityMaxPerTile == 32u);

    const CapacityConfig config = capacity_config();
    CHECK(config.max_volumes == kMaxVolumes);
    CHECK(config.max_per_tile == kMaxVolumesPerTile);
    CHECK(config.max_tiles == kMaxTiles);
    CHECK(config.cap_records_to_per_tile);

    const std::vector<Volume> volumes = make_volumes(257u);
    View view;
    build_view(volumes.data(), volumes.size(), make_camera(), 64u, 64u, 64u, kLegacyMaxPerTile, view);
    REQUIRE(view.record_count == kMaxVolumesPerTile);
    CHECK(view.max_per_tile == kMaxVolumesPerTile);
    CHECK(view.dropped_total == 241u); // 257 inputs, v1 reads only 16
    CHECK(view.dropped_per_tile == 8u); // 16 valid candidates, 8 kept
    CHECK(view.tiles.size() == 4608u);  // GPU upload word count is unchanged
    CHECK(view.tiles_x == 1u);
    CHECK(view.tiles_y == 1u);
    CHECK(tile_count(view, 0u, 0u) <= kMaxVolumesPerTile);

    // Sanitizing never grows a custom config past the storage-backed bounds.
    const CapacityConfig oversized =
        whale::renderer::local_fog::detail::sanitize_capacity({4096u, 4096u, 4096u, false});
    CHECK(oversized.max_volumes == kHighCapacityMaxVolumes);
    CHECK(oversized.max_per_tile == kHighCapacityMaxPerTile);
    CHECK(oversized.max_tiles == kMaxTiles);
}

TEST_CASE(local_fog_capacity_opt_in_accepts_limits) {
    const std::vector<Volume> volumes = make_volumes(256u);
    View view;
    build_view(volumes.data(), volumes.size(), make_camera(), 64u, 64u, 64u, kHighMaxPerTile, kHighCapacity,
               view);
    REQUIRE(view.record_count == 256u);
    CHECK(view.max_per_tile == kHighMaxPerTile);
    CHECK(view.dropped_total == 0u);
    CHECK(view.dropped_per_tile == 0u);
    // All 256 authored volumes are packed exactly once (order is by sort key, not input index).
    std::vector<bool> seen(256u, false);
    for (u32 i = 0; i < view.record_count; ++i) {
        CHECK(view.record_source[i] < 256u);
        if (view.record_source[i] < 256u) {
            seen[view.record_source[i]] = true;
        }
    }
    CHECK(std::all_of(seen.begin(), seen.end(), [](bool value) { return value; }));

    // One tile can hold 32 of the 256 visible records; the rest are counted as tile overflow.
    CHECK(view.tiles_x == 1u);
    CHECK(view.tiles_y == 1u);
    CHECK(tile_count(view, 0u, 0u) == kHighMaxPerTile);
    CHECK(view.dropped_tile_entries == 224u);

    // Opt in through the process-wide setter and confirm the legacy overload follows it.
    {
        ConfigGuard guard;
        set_high_capacity(true);
        CHECK(capacity_config().max_volumes == kHighCapacityMaxVolumes);
        CHECK(capacity_config().max_per_tile == kHighCapacityMaxPerTile);
        View global;
        build_view(volumes.data(), volumes.size(), make_camera(), 64u, 64u, 64u, kHighMaxPerTile, global);
        CHECK(global.record_count == view.record_count);
        CHECK(global.dropped_total == view.dropped_total);
        CHECK(std::memcmp(global.records.data(), view.records.data(), view.record_count * sizeof(Record)) == 0);
        set_high_capacity(false);
        CHECK(capacity_config().max_volumes == kMaxVolumes);
    }
    CHECK(capacity_config().max_volumes == kMaxVolumes);
}

TEST_CASE(local_fog_capacity_257th_volume_dropped_and_counted) {
    std::vector<Volume> volumes = make_volumes(257u);
    // If the 257th volume were considered, its top sort priority would put it in record 0.
    volumes[256u].sort_priority = 999u;
    volumes[256u].center = Vec3(5.0f, 5.0f, -10.0f);

    View view;
    build_view(volumes.data(), volumes.size(), make_camera(), 64u, 64u, 64u, kHighMaxPerTile, kHighCapacity,
               view);
    REQUIRE(view.record_count == 256u);
    CHECK(view.dropped_total == 1u);
    bool packed_dropped_volume = false;
    for (u32 i = 0; i < view.record_count; ++i) {
        packed_dropped_volume = packed_dropped_volume || view.record_source[i] == 256u;
    }
    CHECK(!packed_dropped_volume);
    CHECK_NEAR(view.records[0].axis_z_priority.w, 0.0f, 0.0f);
}

TEST_CASE(local_fog_capacity_tile_overflow_discards_and_counts) {
    // 33rd record beyond the per-tile record cap (v1 cap semantics with -sized limits).
    const std::vector<Volume> volumes = make_volumes(33u);
    const CapacityConfig capped_records{kHighCapacityMaxVolumes, kHighCapacityMaxPerTile, kMaxTiles, true};
    View capped;
    build_view(volumes.data(), volumes.size(), make_camera(), 64u, 64u, 64u, kHighMaxPerTile, capped_records,
               capped);
    CHECK(capped.record_count == 32u);
    CHECK(capped.dropped_per_tile == 1u);
    CHECK(capped.dropped_total == 0u);
    CHECK(tile_count(capped, 0u, 0u) <= kHighMaxPerTile);

    // 33rd visible volume inside a single tile (semantics: the view keeps 33 records).
    View view;
    build_view(volumes.data(), volumes.size(), make_camera(), 64u, 64u, 64u, kHighMaxPerTile, kHighCapacity,
               view);
    REQUIRE(view.record_count == 33u);
    CHECK(tile_count(view, 0u, 0u) == kHighMaxPerTile);
    CHECK(view.dropped_tile_entries == 1u);
    CHECK(view.dropped_per_tile == 0u);
}

TEST_CASE(local_fog_capacity_high_caps_cull_small_scene_identically) {
    ViewCamera camera = make_camera();
    const std::vector<Volume> volumes = {
        make_volume(Vec3(-2.0f, 0.0f, -8.0f), 0.5f), make_volume(Vec3(-2.0f, 0.0f, -10.0f), 0.5f),
        make_volume(Vec3(-2.0f, 0.0f, -12.0f), 0.5f), make_volume(Vec3(2.0f, 0.0f, -8.0f), 0.5f),
        make_volume(Vec3(2.0f, 0.0f, -10.0f), 0.5f),  make_volume(Vec3(2.0f, 0.0f, -12.0f), 0.5f),
    };

    View legacy;
    build_view(volumes.data(), volumes.size(), camera, 128u, 64u, 64u, kLegacyMaxPerTile, kLegacyCapacity,
               legacy);
    View high_same_tile_cap;
    build_view(volumes.data(), volumes.size(), camera, 128u, 64u, 64u, kLegacyMaxPerTile, kHighCapacity,
               high_same_tile_cap);
    View high;
    build_view(volumes.data(), volumes.size(), camera, 128u, 64u, 64u, kHighMaxPerTile, kHighCapacity, high);

    REQUIRE(legacy.record_count == 6u);
    REQUIRE(high.record_count == legacy.record_count);
    CHECK(high_same_tile_cap.record_count == legacy.record_count);
    CHECK(high.max_per_tile == kHighMaxPerTile);
    CHECK(high_same_tile_cap.max_per_tile == kLegacyMaxPerTile);
    CHECK(high.tiles_x == legacy.tiles_x);
    CHECK(high.tiles_y == legacy.tiles_y);
    CHECK(high.tiles_x == 2u);
    CHECK(high.tiles_y == 1u);
    CHECK_NEAR(high.depth_bound_start, legacy.depth_bound_start, 0.0f);

    // Record bytes and the legacy tile-word prefix are identical when the same tile cap is used.
    CHECK(std::memcmp(legacy.records.data(), high_same_tile_cap.records.data(),
                      legacy.record_count * sizeof(Record)) == 0);
    const u32 legacy_words = legacy.tiles_x * legacy.tiles_y * (1u + kLegacyMaxPerTile);
    CHECK(std::memcmp(legacy.tiles.data(), high_same_tile_cap.tiles.data(), legacy_words * sizeof(u32)) == 0);

    // With 32-entry lists the stride differs, but each tile sees the same records in the same order.
    CHECK(high.dropped_tile_entries == 0u);
    for (u32 tile_x = 0; tile_x < legacy.tiles_x; ++tile_x) {
        for (u32 tile_y = 0; tile_y < legacy.tiles_y; ++tile_y) {
            const u32 count = tile_count(legacy, tile_x, tile_y);
            CHECK(tile_count(high, tile_x, tile_y) == count);
            for (u32 slot = 0; slot < count; ++slot) {
                CHECK(tile_entry(high, tile_x, tile_y, slot) == tile_entry(legacy, tile_x, tile_y, slot));
            }
        }
    }
}
