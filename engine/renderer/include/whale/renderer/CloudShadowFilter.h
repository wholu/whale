#pragma once

#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/renderer/CloudShadow.h"

#include <span>
#include <vector>

// CPU mirror of cloud-shadow filter chain.
//

// * a spatial 2x2 gather (`VolumetricCloud.usf:2007-2090`, `MainShadowFilterCS`) that
// shrinks the front depth by its own standard deviation and averages the extinction fields,
// at half the input resolution,
// * a temporal reproject-and-blend (`VolumetricCloud.usf:2165-2220`,
// `MainShadowTemporalProcessCS`) that never filters the depth channel.
//
// The CPU mirror exists so the shader can be verified against an exact host oracle; the RHI pass
// (CloudShadowFilterPass) runs the same math on the GPU.
//
// ---------------------------------------------------------------------------------------------
// v2 opt-in: cloud-shadow temporal history validity + anchor-shift depth reprojection.

// MainShadowTemporalProcessCS
// All v2 entry points are default-off; the original v1 path is byte-identical when the opt-in is
// disabled (temporal weight 1.0 / no history keeps every existing caller unchanged).
//
// Honest deviations from the cited behavior:
// * Whale traces the shadow map at full resolution, so the GPU new-data gate is structurally
// true. The CPU oracle models the gate (a per-texel mask) so it is testable; the GPU shader
// carries the same gate flag and defaults it to 1.

// camera), not from a reference-style float4 uniform.
// * Whale uses standard-Z depth, so the reprojection dummy near-plane depth is 0 (the reference reversed-Z
// uses 1).
// * the reference's depth round trip is km<->cm; Whale stores front depth in km and world positions in
// metres, so the rebase round trip is km<->m (1000, not 100000).
// * The anchor-move epsilon is in metres^2 (not 's float4 comparison units).
// ---------------------------------------------------------------------------------------------

namespace whale::renderer {

// v2 constants, from the cited snapshot. cos(10 degrees) is the exact rotation-cut
// threshold; the anchor epsilon is (1 cm)^2 expressed in Whale's metres^2.
inline constexpr f32 kCloudShadowRotationCutCos = 0.9848077530122080f;
inline constexpr f32 kCloudShadowAnchorEpsilonM2 = 1.0e-4f;

// `r.VolumetricCloud.ShadowMap.SpatialFiltering` (VolumetricCloudRendering.cpp:210-213): the
// value is the number of iterations, and the renderer clamps it to [0, 4]. Default 1.
struct CloudShadowFilterSettings {
    u32 spatial_iterations = 1;
 // `r.VolumetricCloud.ShadowMap.TemporalFiltering.NewFrameWeight`
 // (VolumetricCloudRendering.cpp:215-218): the reference calls it experimental and disables it by
 // default with 1.0, because `prev + 1.0 * (curr - prev) == curr`. Clamped to [0, 1].
    f32 temporal_new_frame_weight = 1.0f;


 // anchor-shift depth reprojection. Default-off keeps every existing caller byte-identical.
    bool temporal_validity_enabled = false;
 // Exact rotation-cut threshold; history is invalid when dot(prev, curr) < this value.
    f32 temporal_rotation_cut_cos = kCloudShadowRotationCutCos;
 // Anchor-move epsilon in metres^2 (squared distance between look-at anchors).
    f32 temporal_anchor_epsilon_m2 = kCloudShadowAnchorEpsilonM2;

    [[nodiscard]] bool temporal_enabled() const {
        return temporal_new_frame_weight < 1.0f - 1.0e-6f;
    }
    [[nodiscard]] bool spatial_enabled() const { return spatial_iterations > 0; }
};

// One 2x2 gather step of the spatial filter. `src` is `src_resolution` * `src_resolution`
// row-major texels and the result is `(src_resolution / 2)` squared. Mirrors
// VolumetricCloud.usf:2069-2084: the front depth becomes `mean - mean(|d - mean|)` and the
// extinction fields are averaged.
[[nodiscard]] std::vector<CloudShadowTexel> filter_cloud_shadow_map(
    std::span<const CloudShadowTexel> src, u32 src_resolution);

// Full spatial chain: `iterations` gather steps, each halving the map. Returns an empty vector
// when `iterations` is zero or the source is empty.
[[nodiscard]] std::vector<CloudShadowTexel> filter_cloud_shadow_map_chain(
    std::span<const CloudShadowTexel> src, u32 src_resolution, u32 iterations);

// Cumulative counters for the v2 path only; left untouched on the v1 path.
struct CloudShadowTemporalStats {
    u32 rotation_cuts = 0;
    u32 anchor_rebases = 0;
    u32 invalid_history_frames = 0;
};

// Rotation cut: history is invalid when dot(prev, curr) < threshold. Non-finite directions are
// always a cut (they would otherwise produce a NaN dot that silently passes any comparison).
[[nodiscard]] bool cloud_shadow_rotation_cut(const Vec3& prev_light_direction,
                                             const Vec3& curr_light_direction, f32 cos_threshold);

// Anchor-moved flag: 1 iff the squared distance between the two light anchors exceeds epsilon.
// Kept separate from the rotation cut so a small rotation stays temporally smoothed.
[[nodiscard]] bool cloud_shadow_anchor_moved(const Vec3& prev_anchor_m, const Vec3& curr_anchor_m,
                                             f32 epsilon_m2);

// Re-express a previous front depth (km) in the current orthographic volume:
// P_m = prev_light_position_m + prev_light_direction * (prev_depth_km * 1000)
// d_km = dot(P_m - curr_light_position_m, curr_light_direction) / 1000
// The km<->m round trip is Whale's version of the reference's km<->cm round trip.
[[nodiscard]] f32 rebase_cloud_shadow_depth_km(f32 prev_depth_km,
                                               const Vec3& prev_light_position_m,
                                               const Vec3& prev_light_direction,
                                               const Vec3& curr_light_position_m,
                                               const Vec3& curr_light_direction);

// Builds a new-data mask for a half-resolution trace mapped into a full-resolution map: the
// representative texel of each 2x2 block has new data; the other three take pure reprojected
// history. This is the CPU oracle's model of the reference's half-res trace -> full-res output gate.
[[nodiscard]] std::vector<u8> cloud_shadow_half_res_new_data_mask(u32 resolution);

// Opt-in controls for the v2 CPU oracle path. Default construction is the disabled v1 path.
struct CloudShadowTemporalValidity {
    bool enabled = false;
    f32 rotation_cut_cos = kCloudShadowRotationCutCos;
    f32 anchor_move_epsilon_m2 = kCloudShadowAnchorEpsilonM2;
 // Empty => every texel has new data (Whale's full-res trace; GPU gate structurally true).
 // Non-empty => resolution^2 entries; a zero entry takes pure reprojected history.
    std::span<const u8> new_data_mask{};
};

struct CloudShadowTemporalState {
 // Previous frame's full-resolution map (empty when no history yet).
    std::vector<CloudShadowTexel> history;
    CloudShadowFrame previous_frame{};
    bool valid = false;
 // v2 stats; unchanged by the v1 path.
    CloudShadowTemporalStats stats{};
};

// Temporal reproject-and-blend. `current` is this frame's trace; `state` carries the previous
// frame's map and its light-space clip matrix. `new_frame_weight` is the reference's
// `TemporalFiltering.NewFrameWeight`: 1.0 keeps the current trace (the reference's disabled default) while
// still advancing the history. Mirrors VolumetricCloud.usf:2184-2218: reproject through
// curr-clip-inverse -> world -> prev-clip, blend with the new-frame weight, and keep the front
// depth unfiltered.
//
// The 4-argument form (the default `validity{}`) is the original v1 path, byte-for-byte.
// Pass a CloudShadowTemporalValidity with `enabled = true` to opt into the v2 history-validity cut,
// anchor-shift depth rebase and new-data gate. The GPU equivalent is enabled with
// CloudShadowFilterSettings::temporal_validity_enabled and driven by CloudShadowFilterPass::update.
[[nodiscard]] std::vector<CloudShadowTexel> blend_cloud_shadow_temporal(
    const CloudShadowFrame& current, std::span<const CloudShadowTexel> current_map,
    CloudShadowTemporalState& state, f32 new_frame_weight,
    const CloudShadowTemporalValidity& validity = {});

} // namespace whale::renderer
