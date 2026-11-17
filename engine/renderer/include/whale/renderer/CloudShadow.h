#pragma once

#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/VolumetricCloud.h"

#include <span>
#include <vector>

// CPU mirror of volumetric cloud shadow map.
//
// The model follows `VolumetricCloud.usf:1787-1955` (SHADER_SHADOW_PS) and
// `VolumetricCloudCommon.ush:40-68` (receiver):
// * a light-space orthographic frame anchored on the planet surface under the camera
// (VolumetricCloudRendering.cpp:1702-1778),
// * a linear march through the cloud shell with 16 base samples, increased toward the horizon
// (VolumetricCloudRendering.cpp:1780-1786),
// * front depth, mean extinction and maximum optical depth written per texel
// (VolumetricCloud.usf:1948-1954),
// * a bilinear receiver that converts the stored path into sun visibility
// (VolumetricCloudCommon.ush:54-68).
//
// the reference renders the map with SHADER_SHADOW_PS and then applies an optional spatial/temporal filter.
// This mirror and the RHI pass implement the trace only; the filter chain is deferred and
// documented in docs/cloud-shadows.md.
//
// Units: world positions and distances are metres; layer altitudes, planet radius and the frame
// extent are kilometres. Density/extinction is per metre.
namespace whale::renderer {

// Directional-light properties the reference exposes on UDirectionalLightComponent
// (DirectionalLightComponent.h:203-234, defaults in DirectionalLightComponent.cpp:348-354).
struct CloudShadowSettings {
 // Map half-extent. the reference's directional-light default is 150 km; the light-proxy fallback used
 // when no proxy is available is 1 km (LightSceneProxy.h:324). The sample default is smaller
 // so the 512-map keeps useful texel density over the near ground.
    f32 extent_km = 32.0f;
 // Stored into the map and applied again by the receiver. the reference bakes strength into the traced
 // extinction (VolumetricCloud.usf:1950-1951) and also lerps the receiver result
 // (DeferredLightPixelShaders.usf:203), so both places use it.
    f32 strength = 1.0f;
 // Added to the front depth in the map, kilometres (VolumetricCloud.usf:1954).
    f32 depth_bias_km = 0.0f;
 // the reference: min(int(512 * CloudShadowMapResolutionScale), 2048) (VolumetricCloudRendering.cpp:399).
    u32 resolution = 512;
 // Base shadow ray count is 16 * scale, clamped to [4, max] (VolumetricCloudRendering.cpp:1782).
    f32 sample_count_scale = 1.0f;
    f32 max_sample_count = 128.0f;
 // Horizon multiplier increases the ray count when the sun is low
 // (VolumetricCloudRendering.cpp:1784-1786, cvar default 2.0).
    f32 horizon_sample_multiplier = 2.0f;
 // Snapping avoids shadow-map shimmering as the camera moves
 // (VolumetricCloudRendering.cpp:1733-1736, cvar default 20 km).
    f32 snap_km = 20.0f;
    bool snap_to_pixel_grid = true;
};

struct CloudShadowFrame {
    Mat4 world_to_light_clip{};
    Mat4 light_clip_to_world{};
 // Direction light travels, i.e. from the sun toward the surface. the reference's
 // `CloudShadowmapLightDir` is the light direction, not the surface-to-light vector.
    Vec3 light_direction{0.0f, -1.0f, 0.0f};
    Vec3 look_at_m{};
    Vec3 light_position_m{};
    f32 far_depth_km = 0.0f;
    f32 extent_km = 0.0f;
    f32 sample_count = 0.0f;
    f32 strength = 0.0f;
    f32 depth_bias_km = 0.0f;
    u32 resolution = 0;
    bool valid = false;
};

// std140 layout shared by shaders/glsl/cloud_shadow_map.comp and the receiver block in
// shaders/glsl/include/cloud_shadow.glsl. Keep the three declarations in sync.
struct CloudShadowUniforms {
    Mat4 world_to_light_clip;
    Mat4 light_clip_to_world;
    Vec4 layer;  // planet radius km, bottom altitude km, layer height km, density 1/m
    Vec4 shape;  // coverage, shape scale 1/m, detail scale 1/m, erosion
    Vec4 light;  // xyz travel direction, w far depth km
    Vec4 params; // x sample count, y strength, z depth bias km, w time seconds
    Vec4 wind;   // x wind x, y wind z, z resolution, w enabled
 // Cloud noise flipbook. The shadow trace reads both; the receiver block declares them so
 // the std140 size stays in sync across all three declarations.
    Vec4 noise;       // x mode, y tiles x, z tiles y, w frame count
    Vec4 noise_scale; // x noise-lattice units per flipbook tile
};
static_assert(sizeof(CloudShadowUniforms) == 240, "CloudShadowUniforms must match std140");

// Builds the light-space orthographic frame. `sun_direction` points toward the sun (the same
// convention as SunLighting::direction); the shadow trace uses its negation. Mirrors
// VolumetricCloudRendering.cpp:1702-1778 in the project's Y-up, [-Z forward] world.
[[nodiscard]] CloudShadowFrame build_cloud_shadow_frame(const Vec3& camera_m,
                                                        const Vec3& sun_direction,
                                                        const CloudLayerParams& layer,
                                                        const CloudShadowSettings& settings);

// What the shadow trace does for one texel. Mirrors the three early-outs in
// VolumetricCloud.usf:1876-1898.
enum class CloudShadowRangeKind : u32 {
    Miss = 0,      // no top-shell hit: write far depth (VolumetricCloud.usf:1896)
    UnderLayer = 1, // inside/below the layer: write zero (VolumetricCloud.usf:1879)
    Trace = 2,      // valid [t_min_km, t_max_km] range
};

struct CloudShadowRange {
    CloudShadowRangeKind kind = CloudShadowRangeKind::Miss;
    f32 t_min_km = 0.0f;
    f32 t_max_km = 0.0f;
};

// Shadow-specific shell selection. Unlike cloud_shell_range() this distinguishes the
// under-layer early-out that the view trace does not need.
[[nodiscard]] CloudShadowRange cloud_shadow_range(const Vec3& origin_km, const Vec3& direction,
                                                  const CloudLayerParams& layer);

struct CloudShadowTexel {
    f32 front_depth_km = 0.0f;
    f32 mean_extinction = 0.0f;   // 1/m, strength-scaled
    f32 max_optical_depth = 0.0f; // unitless, strength-scaled
};

// Traces one texel. `u`, `v` are the texel centre in [0, 1] with v increasing downward, matching
// the reference's `SvPosition * SizeInvSize` mapping (VolumetricCloud.usf:1847).
[[nodiscard]] CloudShadowTexel trace_cloud_shadow_texel(const CloudShadowFrame& frame,
                                                        const CloudLayerParams& layer, f32 u,
                                                        f32 v, f32 time_s = 0.0f);

// Full CPU reference map, row-major, resolution * resolution texels.
[[nodiscard]] std::vector<CloudShadowTexel> render_cloud_shadow_map(
    const CloudShadowFrame& frame, const CloudLayerParams& layer, f32 time_s = 0.0f);

struct CloudShadowSample {
    f32 visibility = 1.0f;
    f32 optical_depth = 0.0f;
    f32 sample_depth_km = 0.0f;
    f32 front_depth_km = 0.0f;
    f32 mean_extinction = 0.0f;
    f32 max_optical_depth = 0.0f;
};

// Bilinear receiver. `world_m` is a world position in metres. The disabled path is strength 0,
// which returns visibility 1 without touching the map. Mirrors
// VolumetricCloudCommon.ush:54-68 plus the receiver-side strength lerp used by the reference's deferred
// lighting (DeferredLightPixelShaders.usf:203).
[[nodiscard]] CloudShadowSample sample_cloud_shadow(const CloudShadowFrame& frame,
                                                    std::span<const CloudShadowTexel> map,
                                                    const Vec3& world_m);

} // namespace whale::renderer
