#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/rhi/Device.h"

#include <array>
#include <cstddef>
#include <optional>
#include <span>
#include <vector>

namespace whale::renderer {

// Lightmaps store baked incident diffuse irradiance. This module follows the reference contract
// documented in docs/lightmaps.md: two RGBA8 coefficient atlases, per-lightmap scale/add ranges,
// a 15-float4 scene-data block and up to four stationary shadow channels.
inline constexpr u32 kLightmapStationaryChannelCount = 4;
inline constexpr u32 kLightmapSceneDataFloat4Stride = 15;
inline constexpr u64 kLightmapSceneDataBytes = kLightmapSceneDataFloat4Stride * 16u;
inline constexpr f32 kLightmapHqBlackPoint = 0.01858136f;
inline constexpr f32 kLightmapLqBlackPoint = 0.00390625f;
inline constexpr f32 kLightmapDefaultDirectionality = 0.6f;
inline constexpr f32 kLightmapDirectionalGain = 0.4f;

enum class LightmapQuality : u32 {
    Low = 0,
    High = 1,
};

// Static lights bake direct + indirect. Stationary lights bake indirect only; their direct
// lighting stays dynamic. Movable lights contribute nothing to the bake.
enum class LightmapMobility : u32 {
    Static = 0,
    Stationary = 1,
    Movable = 2,
};

// ---------------------------------------------------------------------------------------------
// Atlas packing

struct LightmapChartSize {
    u32 width = 0;
    u32 height = 0;
};

struct LightmapAllocation {
    u32 x = 0;
    u32 y = 0;
    u32 width = 0;
    u32 height = 0;
    bool valid = false;

    // Vec4(x / atlas_width, y / atlas_height, width / atlas_width, height / atlas_height).
    [[nodiscard]] Vec4 uv_transform(u32 atlas_width, u32 atlas_height) const;
};

struct LightmapAtlasLayout {
    u32 width = 0;
    u32 height = 0;
    u32 padding = 0;
    std::vector<LightmapAllocation> allocations;
    u32 used_texels = 0;
    bool valid = false;
};

// Deterministic shelf packing in request order. Every chart is surrounded by `padding` texels on
// all four atlas borders and between neighbours. Invalid/oversized charts get an invalid
// allocation; a failed chart never moves or corrupts the charts already placed.
[[nodiscard]] LightmapAtlasLayout pack_lightmap_charts(u32 atlas_width, u32 atlas_height,
                                                       u32 padding,
                                                       std::span<const LightmapChartSize> charts);

// ---------------------------------------------------------------------------------------------
// Stationary shadow channels

struct StationaryLightBounds {
    u64 id = 0;
    Vec3 center{};
    // Non-positive radius means unbounded influence (a directional light), which overlaps every
    // other stationary light.
    f32 radius = 0.0f;
    bool enabled = true;
};

[[nodiscard]] bool stationary_lights_overlap(const StationaryLightBounds& a,
                                             const StationaryLightBounds& b);

struct StationaryChannelAssignment {
    static constexpr u32 kUnassigned = ~0u;

    // Per input light; kUnassigned for disabled lights and for overflow.
    std::vector<u32> channels;
    u32 assigned_count = 0;
    u32 unassigned_count = 0;
    // Number of overlapping light pairs. A non-zero value means the assignment had to colour an
    // overlap graph; unassigned_count > 0 is the reference's invalid-channel diagnostic.
    u32 overlap_pairs = 0;
};

// Greedy graph colouring over sphere influence bounds. Two overlapping lights never share a
// channel. Assignment is deterministic in input order.
[[nodiscard]] StationaryChannelAssignment
assign_stationary_light_channels(std::span<const StationaryLightBounds> lights);

// One-hot mask in channel order. A channel outside [0, 3] returns zero.
[[nodiscard]] Vec4 stationary_shadow_mask(u32 channel);

// dot(masks, stationary_shadow_mask(channel)); returns 1 for an invalid channel (no static
// shadowing), matching the reference's lerp(1, ..., uses_static_shadow).
[[nodiscard]] f32 stationary_static_shadowing(const Vec4& masks, u32 channel);

// ---------------------------------------------------------------------------------------------
// Per-lightmap scene data (FLightmapSceneData layout). VT payloads are zero in this engine.

struct LightmapSceneData {
    Vec4 static_shadow_map_masks{1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 inv_uniform_penumbra_sizes{};
    Vec4 lightmap_coordinate_scale_bias{0.0f, 0.0f, 1.0f, 1.0f};
    Vec4 shadow_map_coordinate_scale_bias{0.0f, 0.0f, 1.0f, 1.0f};
    std::array<Vec4, 2> lightmap_scale{};
    std::array<Vec4, 2> lightmap_add{};
    std::array<u32, 8> vt_packed_page_table{};
    std::array<u32, 20> vt_packed_uniform{};
};

static_assert(sizeof(LightmapSceneData) == kLightmapSceneDataBytes,
              "LightmapSceneData must be 15 float4 (240 bytes)");
static_assert(offsetof(LightmapSceneData, static_shadow_map_masks) == 0);
static_assert(offsetof(LightmapSceneData, inv_uniform_penumbra_sizes) == 16);
static_assert(offsetof(LightmapSceneData, lightmap_coordinate_scale_bias) == 32);
static_assert(offsetof(LightmapSceneData, shadow_map_coordinate_scale_bias) == 48);
static_assert(offsetof(LightmapSceneData, lightmap_scale) == 64);
static_assert(offsetof(LightmapSceneData, lightmap_add) == 96);
static_assert(offsetof(LightmapSceneData, vt_packed_page_table) == 128);
static_assert(offsetof(LightmapSceneData, vt_packed_uniform) == 160);

// ---------------------------------------------------------------------------------------------
// Encoding and CPU reference decode

struct LightmapRange {
    Vec4 scale{1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 add{};
};

struct LightmapHqTexel {
    // Directionality-normalized average color. The reference stores sqrt(UVW) in coefficient 0.
    Vec3 uvw{};
    f32 log_luminance = 0.0f;
    Vec4 sh{0.0f, 0.0f, 0.0f, kLightmapDefaultDirectionality};
};

struct LightmapLqTexel {
    // LogRGB in the reference's [0, 1] log domain (see docs/lightmaps.md).
    Vec3 log_rgb{};
    Vec4 sh{0.0f, 0.0f, 0.0f, kLightmapDefaultDirectionality};
};

struct LightmapEncodedTexel {
    Vec4 coefficient0{};
    Vec4 coefficient1{};
};

[[nodiscard]] f32 lightmap_luminance(const Vec3& color);
[[nodiscard]] f32 lightmap_clamp01(f32 value);

// SH payload in the reference's yzx order: dot(sh, vec4(n.yzx, 1)).
[[nodiscard]] Vec4 lightmap_sh_from_direction(const Vec3& incoming_direction,
                                              f32 ambient = kLightmapDefaultDirectionality,
                                              f32 gain = kLightmapDirectionalGain);
[[nodiscard]] f32 lightmap_directionality(const Vec4& sh, const Vec3& normal);

[[nodiscard]] std::array<LightmapRange, 2>
fit_lightmap_hq_ranges(std::span<const LightmapHqTexel> texels);
[[nodiscard]] std::array<LightmapRange, 2>
fit_lightmap_lq_ranges(std::span<const LightmapLqTexel> texels);

[[nodiscard]] LightmapEncodedTexel
encode_lightmap_hq(const LightmapHqTexel& texel,
                   const std::array<LightmapRange, 2>& ranges);
[[nodiscard]] LightmapEncodedTexel
encode_lightmap_lq(const LightmapLqTexel& texel,
                   const std::array<LightmapRange, 2>& ranges);

// CPU mirrors of shaders/glsl/lightmap.glsl. `data` supplies the coefficient scale/add and, for
// stationary lights, the static shadow masks; `normal` must be unit length.
[[nodiscard]] Vec3 decode_lightmap_hq(const LightmapEncodedTexel& texel,
                                      const LightmapSceneData& data, const Vec3& normal);
[[nodiscard]] Vec3 decode_lightmap_lq(const LightmapEncodedTexel& texel,
                                      const LightmapSceneData& data, const Vec3& normal);

// Builds the log-domain quantities from raw irradiance + a dominant incoming direction.
[[nodiscard]] LightmapHqTexel make_lightmap_hq_texel(const Vec3& irradiance,
                                                     const Vec3& incoming_direction);
[[nodiscard]] LightmapLqTexel make_lightmap_lq_texel(const Vec3& irradiance,
                                                     const Vec3& incoming_direction);

} // namespace whale::renderer
