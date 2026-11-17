#pragma once

// CPU half of the R2 clustered light culling: the 3D cluster grid, the view-space box of every
// cluster, the light record shared with the compute shader, and the reference assignment used to
// validate the GPU path.
//
// This module deliberately knows nothing about the GBuffer, the deferred lighting pass, or the
// FrameGraph. R1 owns those. A lighting pass consumes the buffers exposed by ClusterCuller through
// the accessors declared in ClusterCuller.h; nothing here includes an R1 header.
//
// The layout of every GPU-visible struct is the std430 / std140 contract of
// shaders/glsl/cluster_light_assign.comp. Tests pin the sizes and offsets.

#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

#include <span>

namespace whale::renderer::cluster {

// 16x9 tiles at 1280x720 or 1920x1080 gives 80x80 or 120x120 pixel tiles. The tile count is fixed,
// not the tile size, so no buffer is recreated when the viewport changes.
inline constexpr u32 kDefaultTilesX = 16;
inline constexpr u32 kDefaultTilesY = 9;
inline constexpr u32 kDefaultSlices = 24;
inline constexpr u32 kDefaultClusterCount = kDefaultTilesX * kDefaultTilesY * kDefaultSlices;

// Slice k starts at near * (max_distance / near)^(k / slices); slices are thin near the camera.
inline constexpr f32 kDefaultNearPlane = 0.1f;
inline constexpr f32 kDefaultMaxDistance = 200.0f;

// The last slice starts at max_distance and must reach every visible distance. A fragment farther
// than this is not expected in the level; keep it at or beyond the camera far plane.
inline constexpr f32 kDefaultLastSliceFarDistance = 1000.0f;

// Local-light capacity and the average lights per cluster the index list is sized for:
// 3456 * 64 * 4 B = 884 KB. A cluster that asks for more keeps what fits and the loss is counted.
inline constexpr u32 kMaxLights = 1024;
inline constexpr u32 kMaxLightsPerCluster = 64;
inline constexpr u32 kDefaultIndexCapacity = kDefaultClusterCount * kMaxLightsPerCluster;

// Packed local-shadow handle carried in ClusterLight::spot.z: 0 means "not shadowed this frame"
// and N + 1 selects Lux local shadow record N. Keeping zero as the sentinel avoids the float
// round-trip of 0xFFFFFFFF and makes the unshadowed default exact.
inline constexpr u32 kInvalidShadowIndex = 0u;

struct ClusterGridDesc {
    u32 tiles_x = kDefaultTilesX;
    u32 tiles_y = kDefaultTilesY;
    u32 slices = kDefaultSlices;
    u32 render_width = 1920;
    u32 render_height = 1080;
    f32 near_plane = kDefaultNearPlane;
    f32 max_distance = kDefaultMaxDistance;
    f32 last_slice_far_distance = kDefaultLastSliceFarDistance;

    [[nodiscard]] u32 cluster_count() const { return tiles_x * tiles_y * slices; }
    // A grid the mapping and the shader can evaluate without division by zero or a reversed log.
    [[nodiscard]] bool valid() const;
};

// slice(distance) = floor(log(distance) * scale + bias). scale and bias travel in
// ClusterGridUniforms::viewport so the shader and the CPU boxes agree on every boundary.
struct SliceMapping {
    f32 near_distance = 0.0f;
    f32 max_distance = 0.0f;
    f32 scale = 0.0f;
    f32 bias = 0.0f;
};

// Clamps an invalid near plane to kDefaultNearPlane rather than inventing an infinite range; the
// grid must always be evaluable. desc.valid() reports the configuration the caller asked for.
// slices is the desc's slice count; it must be the same value passed to find_cluster and to the
// shader's uniforms or the boundary arithmetic drifts.
[[nodiscard]] SliceMapping make_slice_mapping(f32 near_plane, f32 max_distance, u32 slices = kDefaultSlices);
// Start of slice in [0, slices]; slice == slices yields max_distance.
[[nodiscard]] f32 slice_start_distance(const SliceMapping& mapping, u32 slice, u32 slices);

struct ClusterCoordinates {
    u32 tile_x = 0;
    u32 tile_y = 0;
    u32 slice = 0;
};

// Fragment at (frag_x, frag_y) pixels, at _view_depth_ along the view direction (positive, -z in
// view space), in a desc.render_width x desc.render_height frame. Twin of the GLSL
// cluster_coordinates(): truncating tile math, clamped to the grid, slice clamped to the last one.
[[nodiscard]] ClusterCoordinates find_cluster(const ClusterGridDesc& desc, const SliceMapping& mapping,
                                              f32 frag_x, f32 frag_y, f32 view_depth);

// tile_x + tile_y * tiles_x + slice * tiles_x * tiles_y.
[[nodiscard]] u32 cluster_index(const ClusterGridDesc& desc, const ClusterCoordinates& coordinates);

// View-space box of one cluster, std430, 32 bytes. w is unused and kept at zero.
struct ClusterAabb {
    Vec4 min_point{};
    Vec4 max_point{};
};

// Builds desc.cluster_count() boxes in cluster-index order. Each box encloses the eight points
// where the four tile-corner rays cross the two slice boundaries. Working from the inverse
// projection keeps every convention of the matrix (finite/infinite far, reverse-Z, Y flip,
// orthographic) without restating it here. The last slice ends at desc.last_slice_far_distance.
void build_cluster_aabbs(const ClusterGridDesc& desc, const Mat4& projection,
                         std::span<ClusterAabb> out_aabbs);

// One local light, std430, 64 bytes. Positions and the spot direction are in VIEW space, the same
// space as the cluster boxes, so the shader performs one clamp per light and cluster.
//   position_range  xyz = view-space position, w = range in metres
//   direction_kind  xyz = normalized spot axis (zero for a point light), w = LightKind
//   color_intensity rgb = linear colour, w = intensity
//   spot            x = cos(inner), y = cos(outer), z = packed shadow handle, w = IES atlas slot
//
// The IES slot is 1-based; 0 means "no profile". The Lux lighting shader samples the atlas bound
// at set 0, binding 5 and multiplies the light colour by the normalized profile value.
enum class LightKind : u32 {
    Point = 0,
    Spot = 1,
};

struct ClusterLight {
    Vec4 position_range{};
    Vec4 direction_kind{};
    Vec4 color_intensity{};
    Vec4 spot{};
};

[[nodiscard]] ClusterLight make_point_light(const Vec3& view_position, f32 range,
                                            const Vec3& color = Vec3::one(), f32 intensity = 1.0f,
                                            u32 shadow_index = kInvalidShadowIndex,
                                            u32 ies_slot = 0u);

// inner/outer are the half-angles of the spot cone in radians. The assignment test uses the range
// sphere only (conservative); the lighting pass applies the cone. `ies_slot` is 1-based; 0 means
// no profile.
[[nodiscard]] ClusterLight make_spot_light(const Vec3& view_position, const Vec3& view_direction, f32 range,
                                           f32 inner_cone_radians, f32 outer_cone_radians,
                                           const Vec3& color = Vec3::one(), f32 intensity = 1.0f,
                                           u32 shadow_index = kInvalidShadowIndex, u32 ies_slot = 0u);

// Sphere versus box test shared by the CPU reference and mirrored by the shader: clamp the centre
// to the box and compare the squared distance to range^2. A range of zero or less reaches nothing.
[[nodiscard]] bool light_reaches_aabb(const ClusterLight& light, const ClusterAabb& aabb);

// One entry per cluster, std430, 8 bytes: first index in ClusterCuller's index buffer and count.
struct ClusterRange {
    u32 offset = 0;
    u32 count = 0;
};

// Per-frame counters, std430, 16 bytes. Mirrors what the compute shader's atomics produce.
struct ClusterStats {
    u32 light_index_count = 0;   // entries requested this frame
    u32 dropped_light_count = 0; // entries that did not fit the capacity or the per-cluster cap
    u32 cluster_count = 0;
    u32 max_lights_per_cluster = 0;
};

// std140 uniform consumed by the culling shader and, later, by the R1 lighting pass.
//   grid     tiles_x, tiles_y, slices, light_count
//   viewport render_width, render_height, slice_scale, slice_bias
//   depth    near_plane, max_distance, index_capacity, max_lights_per_cluster
//   counts   cluster_count, 0, 0, 0
struct ClusterGridUniforms {
    Vec4 grid{};
    Vec4 viewport{};
    Vec4 depth{};
    Vec4 counts{};
};

[[nodiscard]] ClusterGridUniforms build_cluster_uniforms(const ClusterGridDesc& desc,
                                                         const SliceMapping& mapping, u32 light_count,
                                                         u32 index_capacity, u32 max_lights_per_cluster);

// Reference light assignment, no atomics: clusters are visited in index order and each compacted
// list is written at a running cursor. This is the brute-force oracle for the GPU test and the
// fallback for a device without compute.
//   aabbs.size() must be >= desc.cluster_count()
//   ranges.size() must be >= desc.cluster_count()
//   indices is the index-list capacity; max_lights_per_cluster bounds one cluster independently.
void assign_lights_cpu(const ClusterGridDesc& desc, std::span<const ClusterAabb> aabbs,
                       std::span<const ClusterLight> lights, std::span<ClusterRange> ranges,
                       std::span<u32> indices, ClusterStats& stats,
                       u32 max_lights_per_cluster = kMaxLightsPerCluster);

// True when every GPU-visible struct matches the std430/std140 contract in the compute shader.
[[nodiscard]] bool verify_layout();

} // namespace whale::renderer::cluster
