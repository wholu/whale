#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <algorithm>
#include <array>

namespace whale::renderer::local_fog {

// Per-view capacity. The reference's default per-tile cap is 32; the engine keeps a smaller,
// fixed budget that fits the 16-record constant buffer used by the froxel pass.
inline constexpr u32 kMaxVolumes = 16;
inline constexpr u32 kMaxVolumesPerTile = 8;
inline constexpr u32 kMaxTiles = 512;
inline constexpr u32 kDefaultTilePixelSize = 64;
inline constexpr u32 kRecordFloatCount = 28;
inline constexpr u32 kRecordBytes = kRecordFloatCount * sizeof(f32);

// Opt-in capacity. uses
// TileMaxInstanceCount = 32, a 32-volume per-tile build limit and up to 256 view volumes.

// defaults and the legacy code path is selected by kLegacyCapacity.
inline constexpr u32 kHighCapacityMaxVolumes = 256;
inline constexpr u32 kHighCapacityMaxPerTile = 32;

// Per-view capacity selection. The v1 path (cap_records_to_per_tile = true) also uses the

// path keeps up to `max_volumes` records in the view and caps each tile's list separately, so a
// tile overflow can be counted instead of silently losing volumes from the whole view.
struct CapacityConfig {
    u32 max_volumes = kMaxVolumes;
    u32 max_per_tile = kMaxVolumesPerTile;
    // The tile grid is bounded by the fixed GPU tile storage (kMaxTiles); asking for more is
    // clamped, never allocated past the backing array.
    u32 max_tiles = kMaxTiles;
    bool cap_records_to_per_tile = true;
};

inline constexpr CapacityConfig kLegacyCapacity{kMaxVolumes, kMaxVolumesPerTile, kMaxTiles, true};
inline constexpr CapacityConfig kHighCapacity{kHighCapacityMaxVolumes, kHighCapacityMaxPerTile, kMaxTiles,
                                              false};

namespace detail {

// Clamps any caller-supplied config into the storage bounds above. Kept inline so both the
// config setter and build_view apply the exact same safety rules.
[[nodiscard]] inline CapacityConfig sanitize_capacity(CapacityConfig config) {
    config.max_volumes = std::clamp(config.max_volumes, 1u, kHighCapacityMaxVolumes);
    config.max_per_tile = std::clamp(config.max_per_tile, 1u, kHighCapacityMaxPerTile);
    config.max_tiles = std::clamp(config.max_tiles, 1u, kMaxTiles);
    config.max_per_tile = std::min(config.max_per_tile, config.max_volumes);
    return config;
}

} // namespace detail

// Authored volume. The ellipsoid is a unit sphere transformed by (`axis_x`, `axis_y`, `axis_z`)
// and `scale`; `axis_z` is the height axis. Units are metres.
struct Volume {
    Vec3 center{};
    Vec3 axis_x{1.0f, 0.0f, 0.0f};
    Vec3 axis_y{0.0f, 1.0f, 0.0f};
    Vec3 axis_z{0.0f, 0.0f, 1.0f};
    f32 scale = 1.0f;
    f32 start_distance = 0.0f;
    f32 radial_extinction = 0.0f; // 1/m at the centre
    f32 height_extinction = 0.0f; // 1/m at height_offset
    f32 height_falloff = 0.01f;   // 1/m
    f32 height_offset = 0.0f;     // metres on the local Z axis
    Vec3 albedo{1.0f, 1.0f, 1.0f};
    Vec3 emissive{0.0f, 0.0f, 0.0f};
    f32 phase_g = 0.0f;
    u32 sort_priority = 0;
};

// Camera basis used for tile culling. `right` and `up` are already scaled by the projection
// (tan(fov/2) * aspect and tan(fov/2)) so a direction is `forward + right * ndc.x + up * ndc.y`.
struct ViewCamera {
    Vec3 position{};
    Vec3 forward{0.0f, 0.0f, -1.0f};
    Vec3 right{1.0f, 0.0f, 0.0f};
    Vec3 up{0.0f, 1.0f, 0.0f};
    f32 near_plane = 0.1f;
};

// std430-compatible record. The trailing components are documented in docs/local-fog-volumes.md.
struct Record {
    Vec4 center_scale;
    Vec4 axis_x_start;
    Vec4 axis_y_offset;
    Vec4 axis_z_priority;
    Vec4 extinction_phase;
    Vec4 albedo;
    Vec4 emissive;
};
static_assert(sizeof(Record) == kRecordBytes, "local fog record layout must match the shader");

// Tile-list storage. The backing array is sized for the 32-entry lists, but size
// deliberately reports the v1 word count: the existing GPU upload paths allocate fixed-size
// storage buffers from kMaxTiles / kMaxVolumesPerTile and upload exactly `tiles.size()` words.
// High-capacity views are therefore CPU-only until those buffers are resized; keeping size()
// at the legacy count leaves the default path byte-identical and always in bounds.
class TileListBuffer {
public:
    static constexpr usize kLegacyWordCount = static_cast<usize>(kMaxTiles) * (1u + kMaxVolumesPerTile);
    static constexpr usize kStorageWordCount = static_cast<usize>(kMaxTiles) * (1u + kHighCapacityMaxPerTile);

    [[nodiscard]] u32* data() noexcept { return words_.data(); }
    [[nodiscard]] const u32* data() const noexcept { return words_.data(); }
    [[nodiscard]] constexpr usize size() const noexcept { return kLegacyWordCount; }
    [[nodiscard]] constexpr usize storage_size() const noexcept { return kStorageWordCount; }
    u32& operator[](usize index) noexcept { return words_[index]; }
    [[nodiscard]] u32 operator[](usize index) const noexcept { return words_[index]; }
    [[nodiscard]] auto begin() noexcept { return words_.begin(); }
    [[nodiscard]] auto end() noexcept { return words_.end(); }
    [[nodiscard]] auto begin() const noexcept { return words_.begin(); }
    [[nodiscard]] auto end() const noexcept { return words_.end(); }

private:
    std::array<u32, kStorageWordCount> words_{};
};

// Per-view data. `tiles` stores one count followed by `max_per_tile` indices per tile.
struct View {
    // Storage is reserved for the opt-in high cap; the default path still writes at most
    // kMaxVolumes records and uploads only the legacy tile word count.
    std::array<Record, kHighCapacityMaxVolumes> records{};
    TileListBuffer tiles{};
    u32 record_count = 0;
    u32 tiles_x = 0;
    u32 tiles_y = 0;
    u32 tile_pixel_size = 0;
    u32 max_per_tile = 0;
    f32 depth_bound_start = 0.0f;
    // For each packed record, the index of the source volume in the caller's
    // array. Lets CPU tools map a tile-list entry back to an authored volume.
    std::array<u32, kHighCapacityMaxVolumes> record_source{};

    // Overflow counters, reset on every build_view. `dropped_total` counts input volumes beyond
    // the view capacity; `dropped_per_tile` counts valid volumes cut from the record list by the
    // v1 per-tile record cap; `dropped_tile_entries` counts visible volumes past a tile's list.
    u32 dropped_total = 0;
    u32 dropped_per_tile = 0;
    u32 dropped_tile_entries = 0;

    [[nodiscard]] bool empty() const { return record_count == 0; }
    [[nodiscard]] u32 dropped() const { return dropped_total + dropped_per_tile + dropped_tile_entries; }
};

[[nodiscard]] bool valid(const Volume& volume);

// Orthonormalizes the basis and packs one record. Invalid volumes produce a zeroed record.
[[nodiscard]] Record pack_record(const Volume& volume);

// Clamps to the reference's 10 m (1000 cm) default and its 10 cm floor.
[[nodiscard]] f32 global_start_distance(f32 configured_metres);

[[nodiscard]] f32 distance_to_view(const Volume& volume, const ViewCamera& camera);
[[nodiscard]] f32 view_start_distance(const View& view, f32 global_start);

// Process-wide capacity selection used by the legacy build_view overload. Set once during setup;
// defaults to kLegacyCapacity so the v1 16/8 behavior is unchanged unless explicitly opted in.
[[nodiscard]] CapacityConfig capacity_config();
void set_capacity_config(const CapacityConfig& config);
void set_high_capacity(bool enabled);

// Validates, sorts (priority then view distance, descending), caps, packs and tile-culls.
// The legacy overload uses the process-wide config above; the overload taking a config is
// explicit (preferred for tests and for mixed-capacity callers).
void build_view(const Volume* volumes, usize count, const ViewCamera& camera, u32 viewport_width,
                u32 viewport_height, u32 tile_pixel_size, u32 max_per_tile, View& out);
void build_view(const Volume* volumes, usize count, const ViewCamera& camera, u32 viewport_width,
                u32 viewport_height, u32 tile_pixel_size, u32 max_per_tile, const CapacityConfig& config,
                View& out);

// Henyey-Greenstein phase, normalized over the sphere.
[[nodiscard]] f32 phase_hg(f32 g, f32 cos_theta);

struct Medium {
    f32 radial_optical_depth = 0.0f;
    f32 height_optical_depth = 0.0f;
    f32 optical_depth = 0.0f;
    f32 coverage = 0.0f;
};

// Analytic integral over the ray segment [start_distance, max_distance]. This is the CPU
// reference for the froxel path and the only local-fog shading path when the volumetric fog is
// unavailable.
[[nodiscard]] Medium integrate_volume(const Volume& volume, Vec3 origin, Vec3 direction, f32 max_distance,
                                      f32 start_distance);

// Opt-in SH sky diffuse lobe. `sh_l0` is the constant (ambient) term; `sh_l1` is the
// directional gradient whose dot product with the sample direction modulates it. Whale
// supplies its own authored coefficients here -- this is NOT a measured sky capture.
struct FogSkySh {
    f32 sh_l0 = 0.0f;
    Vec3 sh_l1{0.0f, 0.0f, 0.0f};
};

// Simple real-SH diffuse evaluation of `sh` along `dir`: L0 + dot(L1, dir), clamped to >= 0.

// GetSkySHDiffuseSimple. `dir` is used
// as-is (not normalized), matching the reference's ray_dir * -phase_g input. Non-finite
// coefficients or direction components are treated as zero so the result stays finite.
[[nodiscard]] f32 fog_sky_sh_diffuse(const FogSkySh& sh, const Vec3& dir);

struct RayLighting {
    Vec3 sun_color{}; // RGB * illuminance
    Vec3 to_light{0.0f, 1.0f, 0.0f};
    f32 ambient = 0.0f;

    // Opt-in SH sky lighting. Disabled by default so the scalar-ambient path is unchanged.
    // When `sky_sh_enabled`, evaluate_ray adds a sky diffuse lobe evaluated along
    // ray_dir * -phase_g, scaled by sky_color, sky_visibility and volumetric intensity.
    bool sky_sh_enabled = false;
    Vec3 sky_color{0.0f, 0.0f, 0.0f};
    f32 sky_visibility = 0.0f;
    f32 sky_volumetric_scattering_intensity = 0.0f;
    FogSkySh sky_sh{};
};

struct RayResult {
    Vec3 in_scattering{};
    f32 transmittance = 1.0f;
};

// Sorts the volumes by the reference key and composites them far-to-near.
[[nodiscard]] RayResult evaluate_ray(const Volume* volumes, usize count, Vec3 origin, Vec3 direction,
                                     f32 max_distance, const RayLighting& lighting, f32 global_start);

// CPU reference for the full-resolution analytic splat path. Uses the view's
// tile list for the pixel's tile, so it composites only the volumes a splat
// shader would see. Directly comparable to evaluate_ray over the same subset.
[[nodiscard]] RayResult splat_pixel(const Volume* volumes, const View& view, Vec3 origin, Vec3 direction,
                                    f32 max_distance, const RayLighting& lighting, f32 global_start,
                                    u32 pixel_x, u32 pixel_y);

struct Plane {
    Vec3 normal{};
    f32 distance = 0.0f;
};

// Five inward-facing planes for one tile. Zero-normal planes are ignored by sphere_visible().
[[nodiscard]] std::array<Plane, 5> tile_planes(const ViewCamera& camera, u32 tile_x, u32 tile_y,
                                               u32 viewport_width, u32 viewport_height, u32 tile_pixel_size);

[[nodiscard]] bool sphere_visible(const Plane* planes, usize plane_count, Vec3 center, f32 radius);

} // namespace whale::renderer::local_fog
