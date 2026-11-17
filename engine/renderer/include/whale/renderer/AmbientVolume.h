#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/rhi/Device.h"

#include <array>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace whale::renderer {

// AmbientVolume: local ambient lighting zones.
//
// A volume is an oriented box or ellipsoid that modulates the ambient (indirect) lighting of
// everything inside it. It is the clean-room whale equivalent of the Ambient Lighting
// Volume contract described in resources/; no code, identifier, constant or buffer
// format is shared with it (see docs/design/clean-room-policy.md and docs/ambient-volumes.md).
//
// Radiometric contract
// --------------------
// The global ambient is the split-sum IBL diffuse/specular pair (shaders/glsl/include/ibl.glsl),
// optionally replaced by the Glint probe field. A volume NEVER adds a second ambient term:
//   * `diffuse_tint` and `specular_tint` multiply the ambient that is already there;
//   * `radiance` (E/pi, the same quantity the IBL irradiance cube stores) REPLACES the diffuse
//     ambient at `radiance_weight`, so a stylized "warm room" or "cold cave" zone does not double
//     count the sky;
//   * outside every volume the identity sample (tint 1, radiance weight 0) is returned, so the
//     sky/Glint fallback is unchanged.
//
// Overlap resolve
// ---------------
// Volumes are ordered by descending priority, then ascending view distance, then ascending
// authored index. That order is deterministic and is the only order the grid lists use. The
// consumer walks a voxel list backwards (lowest priority first) and composites each covering
// volume, so the highest-priority volume always ends up on top. A voxel list is capped at
// kAmbientVolumeMaxPerVoxel entries; lower priority volumes are dropped deterministically.

inline constexpr u32 kMaxAmbientVolumes = 64;
// Hard cap per culling-grid axis. The grid is a plain storage buffer (see docs/ambient-volumes.md
// for why this uses a buffer rather than a 3D texture).
inline constexpr u32 kAmbientVolumeMaxGridAxis = 64;
inline constexpr u32 kAmbientVolumeMaxPerVoxelLimit = 8;
inline constexpr u32 kAmbientVolumeInvalidIndex = 0xFFFFFFFFu;
// Seven vec4 rows per record: 3 unit-transform rows, falloff/flags, diffuse tint/fade,
// specular tint/priority, radiance/soft-transition.
inline constexpr u32 kAmbientVolumeRecordVec4 = 7;
inline constexpr u32 kAmbientVolumeRecordBytes = kAmbientVolumeRecordVec4 * 16;
inline constexpr u32 kAmbientVolumeDefaultGridX = 32;
inline constexpr u32 kAmbientVolumeDefaultGridY = 16;
inline constexpr u32 kAmbientVolumeDefaultGridZ = 32;
inline constexpr u32 kAmbientVolumeDefaultMaxPerVoxel = 4;

enum class AmbientVolumeShape : u32 {
    Box = 0,
    Sphere = 1,
};

enum class AmbientVolumeBlend : u32 {
    // tint = tint * mix(1, volume_tint, weight). Art-direct a zone without washing it out.
    Multiply = 0,
    // tint = mix(tint, volume_tint, weight). Lets a volume fully replace the ambient tint.
    Alpha = 1,
};

// Authored volume description. `rotation_euler` is XYZ radians (R = Rz * Ry * Rx) and defines
// the local axes; `half_extent` is the local half size in world units. A sphere becomes an
// ellipsoid when the half extents differ.
struct AmbientVolume {
    Vec3 center{0.0f, 0.0f, 0.0f};
    Vec3 half_extent{1.0f, 1.0f, 1.0f};
    Vec3 rotation_euler{0.0f, 0.0f, 0.0f};
    // Multiplies the ambient diffuse/specular. Values above 1 brighten; negative is clamped to 0.
    Vec3 diffuse_tint{1.0f, 1.0f, 1.0f};
    Vec3 specular_tint{1.0f, 1.0f, 1.0f};
    // Local ambient radiance (E/pi) that replaces the sky/Glint diffuse ambient by weight.
    Vec3 radiance{0.0f, 0.0f, 0.0f};
    bool use_radiance = false;
    AmbientVolumeShape shape = AmbientVolumeShape::Box;
    AmbientVolumeBlend blend = AmbientVolumeBlend::Multiply;
    // Distance over which coverage ramps from 1 at the inset surface to 0 at the volume surface,
    // in world units. 0 gives a hard edge.
    f32 soft_transition = 1.0f;
    // Larger wins when volumes overlap. Equal priorities fall back to view distance.
    f32 priority = 0.0f;
    // Distance from the camera to the volume centre beyond which the volume is culled entirely.
    // 0 disables distance culling.
    f32 cull_distance = 0.0f;
    // Distance in front of cull_distance over which coverage fades to 0. 0 is a hard cut.
    f32 cull_fade_range = 0.0f;
    bool visible = true;
};

// One GPU record. std140-compatible: 112 bytes, every member 16-byte aligned.
struct AmbientVolumeGpuRecord {
    Vec4 unit_rows[3];          // world -> unit volume (surface at |axis| = 1)
    Vec4 falloff_flags;         // xyz = half_extent / soft_transition, w = flags
    Vec4 diffuse_tint_fade;     // rgb = diffuse tint, w = per-view distance fade
    Vec4 specular_tint_priority; // rgb = specular tint, w = priority
    Vec4 radiance_soft;         // rgb = local radiance E/pi, w = soft transition distance
};
static_assert(sizeof(AmbientVolumeGpuRecord) == kAmbientVolumeRecordBytes);
static_assert(offsetof(AmbientVolumeGpuRecord, falloff_flags) == 48);
static_assert(offsetof(AmbientVolumeGpuRecord, diffuse_tint_fade) == 64);
static_assert(offsetof(AmbientVolumeGpuRecord, specular_tint_priority) == 80);
static_assert(offsetof(AmbientVolumeGpuRecord, radiance_soft) == 96);

inline constexpr u32 kAmbientVolumeFlagSphere = 1u << 0u;
inline constexpr u32 kAmbientVolumeFlagAlphaBlend = 1u << 1u;
inline constexpr u32 kAmbientVolumeFlagRadiance = 1u << 2u;

// std140 header + flattened record array. The shader declares the same block with
// `vec4 records[kMaxAmbientVolumes * 7]` so a driver cannot insert a different array stride.
struct alignas(16) Uint4 {
    u32 x = 0;
    u32 y = 0;
    u32 z = 0;
    u32 w = 0;
};

struct alignas(16) AmbientVolumeParams {
    Vec4 grid_min{0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 grid_max{1.0f, 1.0f, 1.0f, 0.0f};
    Uint4 grid_resolution{1, 1, 1, 0};
    // x = volume count, y = enabled, z = max per voxel, w = grid stride (max per voxel + 1).
    Uint4 counts{0, 0, 0, 0};
    Vec4 records[kMaxAmbientVolumes * kAmbientVolumeRecordVec4]{};
};
static_assert(offsetof(AmbientVolumeParams, records) == 64);
static_assert(sizeof(AmbientVolumeParams) == 64 + kMaxAmbientVolumes * kAmbientVolumeRecordBytes);

// Per-view prepared state. `params` is uploaded as a uniform buffer and `grid` as a storage
// buffer. Grid layout: `voxel * stride + 0` = entry count, then the sorted volume indices.
struct AmbientVolumeFrame {
    AmbientVolumeParams params{};
    std::vector<u32> grid;
    std::array<u32, 3> grid_resolution{kAmbientVolumeDefaultGridX, kAmbientVolumeDefaultGridY,
                                       kAmbientVolumeDefaultGridZ};
    u32 max_per_voxel = kAmbientVolumeDefaultMaxPerVoxel;
    u32 volume_count = 0;
    bool enabled = false;
    Vec3 bounds_min{0.0f, 0.0f, 0.0f};
    Vec3 bounds_max{1.0f, 1.0f, 1.0f};

    [[nodiscard]] u32 grid_stride() const { return max_per_voxel + 1u; }
    [[nodiscard]] u32 voxel_count() const {
        return grid_resolution[0] * grid_resolution[1] * grid_resolution[2];
    }
    // Clamped voxel coordinate for a world position. Positions outside the grid use the nearest
    // border voxel; the coverage test still rejects the volume if the point is not inside it.
    [[nodiscard]] std::array<u32, 3> voxel_for(const Vec3& world) const;
    // Clamped linear voxel index for a world position.
    [[nodiscard]] u32 voxel_index_for(const Vec3& world) const;
    // Stored entry count for a clamped voxel coordinate.
    [[nodiscard]] u32 voxel_entry_count(u32 x, u32 y, u32 z) const;
};

// Local ambient sample returned by the CPU reference and mirrored in
// shaders/glsl/include/ambient_volume.glsl.
struct AmbientVolumeSample {
    Vec3 diffuse_tint{1.0f, 1.0f, 1.0f};
    Vec3 specular_tint{1.0f, 1.0f, 1.0f};
    Vec3 radiance{0.0f, 0.0f, 0.0f};
    f32 radiance_weight = 0.0f;
    // Highest blended coverage (diagnostic / debug view).
    f32 coverage = 0.0f;
    // Highest-priority covering volume in sorted order, or kAmbientVolumeInvalidIndex.
    u32 volume = kAmbientVolumeInvalidIndex;
    // Grid entries considered and whether the sample point was inside the grid bounds.
    u32 considered = 0;
    bool inside_grid = false;
};

// Builds the world -> unit transform rows and pending per-view record data.
[[nodiscard]] AmbientVolumeGpuRecord pack_ambient_volume(const AmbientVolume& volume,
                                                         f32 distance_fade);
// World position -> unit volume coordinates for a record (CPU mirror of the shader).
[[nodiscard]] Vec3 ambient_volume_unit_position(const AmbientVolumeGpuRecord& record,
                                                const Vec3& world);
// Coverage of one record at a world position: 0 outside, ramping to 1 over soft_transition,
// multiplied by the packed distance fade.
[[nodiscard]] f32 ambient_volume_coverage(const AmbientVolumeGpuRecord& record,
                                          const Vec3& world);
// Conservative world AABB of a volume (sphere bound for the ellipsoid case).
void ambient_volume_bounds(const AmbientVolume& volume, Vec3& out_min, Vec3& out_max);
// Distance fade for a camera/volume pair. 0 means the volume is culled this view.
[[nodiscard]] f32 ambient_volume_distance_fade(const AmbientVolume& volume,
                                               const Vec3& camera_position);

// Sorts, applies cull distance/fade and builds the compact per-voxel grid. Deterministic for a
// fixed input order, camera and grid configuration. `out` is fully overwritten.
void prepare_ambient_volumes(std::span<const AmbientVolume> volumes, const Vec3& camera_position,
                             std::array<u32, 3> grid_resolution, u32 max_per_voxel,
                             AmbientVolumeFrame& out, std::string* error = nullptr);

// CPU reference of the shader's grid lookup + priority composite.
[[nodiscard]] AmbientVolumeSample sample_ambient_volumes(const AmbientVolumeFrame& frame,
                                                         const Vec3& world);

// Text format loader output. `grid_resolution` and `max_per_voxel` come from the optional
// `grid`/`max_per_voxel` directives and fall back to the defaults.
struct AmbientVolumeFile {
    std::vector<AmbientVolume> volumes;
    std::array<u32, 3> grid_resolution{kAmbientVolumeDefaultGridX, kAmbientVolumeDefaultGridY,
                                       kAmbientVolumeDefaultGridZ};
    u32 max_per_voxel = kAmbientVolumeDefaultMaxPerVoxel;
};

// Text format loader. Errors carry a 1-based line number. Unknown keys and malformed values are
// rejected; an empty file is valid and yields zero volumes.
[[nodiscard]] bool load_ambient_volumes(const std::filesystem::path& path, AmbientVolumeFile& out,
                                        std::string* error = nullptr);

// Two overlapping volumes for `whale_pbr --ambient-volume-demo`: a warm multiply box under the
// courtyard and a cool alpha-blended sphere that overlaps it. Deterministic.
[[nodiscard]] std::vector<AmbientVolume> ambient_volume_demo_scene();

// GPU owner: one uniform buffer (header + records) and one host-visible storage buffer (grid)
// per frame slot, plus a descriptor set. The layout is deliberately small:
//   binding 0: AmbientVolumeParams uniform buffer
//   binding 1: grid storage buffer (std430 uint[])
// Bind the set at the set index the consuming pass reserves (8 deferred, 6 forward PBR).
class AmbientVolumeField {
public:
    static constexpr u32 kParamsBinding = 0;
    static constexpr u32 kGridBinding = 1;

    AmbientVolumeField();
    ~AmbientVolumeField();

    AmbientVolumeField(const AmbientVolumeField&) = delete;
    AmbientVolumeField& operator=(const AmbientVolumeField&) = delete;
    AmbientVolumeField(AmbientVolumeField&&) = delete;
    AmbientVolumeField& operator=(AmbientVolumeField&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, u32 frames_in_flight,
                              std::array<u32, 3> grid_resolution = {kAmbientVolumeDefaultGridX,
                                                                    kAmbientVolumeDefaultGridY,
                                                                    kAmbientVolumeDefaultGridZ},
                              u32 max_per_voxel = kAmbientVolumeDefaultMaxPerVoxel);
    void destroy();
    [[nodiscard]] bool valid() const;

    [[nodiscard]] std::array<u32, 3> grid_resolution() const { return grid_resolution_; }
    [[nodiscard]] u32 max_per_voxel() const { return max_per_voxel_; }
    [[nodiscard]] const rhi::DescriptorSetLayout* descriptor_layout() const {
        return layout_.get();
    }
    [[nodiscard]] rhi::DescriptorSet* descriptor_set(u32 slot);
    [[nodiscard]] const rhi::Buffer* params_buffer(u32 slot) const;
    [[nodiscard]] const rhi::Buffer* grid_buffer(u32 slot) const;

    // Uploads one prepared frame. The grid resolution must match create(); the grid write is
    // skipped when `frame` is disabled. Returns false on a size/config mismatch.
    [[nodiscard]] bool upload(u32 slot, const AmbientVolumeFrame& frame);

private:
    struct Slot {
        std::unique_ptr<rhi::Buffer> params;
        std::unique_ptr<rhi::Buffer> grid;
        std::unique_ptr<rhi::DescriptorSet> set;
    };

    rhi::Device* device_ = nullptr;
    std::array<u32, 3> grid_resolution_{1, 1, 1};
    u32 max_per_voxel_ = 1;
    u32 grid_stride_ = 2;
    u64 grid_bytes_ = 0;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::vector<Slot> slots_;
};

} // namespace whale::renderer
