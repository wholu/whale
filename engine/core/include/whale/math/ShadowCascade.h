#pragma once

#include "whale/math/AABB.h"
#include "whale/math/Frustum.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

#include <vector>

namespace whale {

inline constexpr u32 kMaxShadowCascades = 4;

// Configuration for a single directional light. Distances are in meters; biases are in world
// units (constant) and shadow-map texels (normal offset).
struct ShadowSettings {
    u32 cascade_count = 4;
    f32 max_distance = 120.0f;
    f32 split_lambda = 0.65f;
    u32 resolution = 2048;
    u32 pcf_taps = 3;
    f32 constant_bias = 0.01f;
    f32 normal_bias = 1.5f;
    f32 fade_fraction = 0.10f;
    // PCSS receiver. Off by default so the hard/PCF output is unchanged. The renderer's
    // PcssSettings mirrors these defaults; light size is in world metres, max penumbra is in
    // shadow texels.
    bool pcss = false;
    f32 pcss_light_size = 0.08f;
    f32 pcss_max_penumbra = 32.0f;
    u32 pcss_blocker_samples = 16;
    u32 pcss_filter_samples = 16;
    f32 pcss_receiver_slope_bias = 0.02f;
};

// Camera parameters required to fit cascades. Kept independent of renderer::Camera so that the
// cascade math stays in whale_core and is unit-testable without a graphics device.
struct ShadowCameraView {
    Vec3 position{};
    Vec3 forward{0.0f, 0.0f, -1.0f};
    Vec3 right{1.0f, 0.0f, 0.0f};
    Vec3 up{0.0f, 1.0f, 0.0f};
    f32 tan_half_fov_y = 0.57735026919f;
    f32 aspect = 1.0f;
    f32 near_plane = 0.1f;
    f32 far_plane = 1000.0f;
};

struct ShadowCascade {
    f32 split_near = 0.0f;
    f32 split_far = 0.0f;
    f32 fade_start = 0.0f;
    f32 texel_world_size = 0.0f;
    f32 depth_range = 0.0f;

    // Snapped bounding sphere in world space. The orthographic fit encloses it exactly.
    Vec3 center{};
    f32 radius = 0.0f;

    Mat4 view{};
    Mat4 view_proj{};
    // Expanded light-space volume used to select casters (guard band in XY and Z).
    Frustum cull_frustum{};
    AABB caster_bounds{};
};

// A world axis least aligned with the light direction, projected perpendicular to it. This keeps
// the shadow frame from rolling as the light moves and avoids the look-at singularity overhead.
[[nodiscard]] Vec3 stable_up(const Vec3& light_direction);

// Geometric split distances (log/uniform blend) for count cascades. The first entry is the camera
// near plane, the last is min(settings.max_distance, camera_far). Distances are strictly increasing.
[[nodiscard]] std::vector<f32> compute_cascade_splits(const ShadowSettings& settings, f32 camera_near,
                                                      f32 camera_far);

// light_direction points in the direction the light travels (from the sun toward the scene).
// Each cascade is fitted around the camera sub-frustum with a stable bounding sphere, the light
// XY is snapped to the texel grid, and Z is left unsnapped so shadow length stays constant.
[[nodiscard]] std::vector<ShadowCascade> build_shadow_cascades(const ShadowCameraView& camera,
                                                               const Vec3& light_direction,
                                                               const ShadowSettings& settings);

} // namespace whale
