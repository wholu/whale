#pragma once

// Percentage-closer soft shadows (PCSS), CPU reference.
//
// The receiver shaders (shaders/glsl/include/shadow.glsl) implement the same contract for both
// shadow paths: cascaded maps and the paged Umbra atlas. This reference keeps the algorithm
// deterministic and device-free so the unit tests can pin the blocker search, the penumbra
// estimate, the sample clamps and the lit fallbacks without a GPU.

#include "whale/math/Vec.h"

namespace whale::renderer {

// Hard ceiling shared by the shader loops and the CPU recursion. The loops use a compile-time
// bound so a bad uniform cannot create an unbounded shader loop.
inline constexpr u32 kPcssMaxSamples = 32;
inline constexpr f32 kPcssMaxPenumbra = 64.0f; // shadow texels; shader searches clamp to this

// Defaults are deliberately conservative: contact shadows stay crisp because the penumbra is
// derived from the receiver-to-blocker distance, not from a constant blur radius.
inline constexpr f32 kPcssDefaultLightSize = 0.08f;       // world metres
inline constexpr f32 kPcssDefaultMaxPenumbra = 32.0f;     // shadow texels
inline constexpr u32 kPcssDefaultBlockerSamples = 16;
inline constexpr u32 kPcssDefaultFilterSamples = 16;
inline constexpr f32 kPcssDefaultReceiverSlopeBias = 0.02f; // world metres per tangent unit

// Knobs mirrored by ShadowUniforms / UmbraGpuParams and by ShadowSettings.
struct PcssSettings {
    bool enabled = false;
    f32 light_size = kPcssDefaultLightSize;
    f32 max_penumbra = kPcssDefaultMaxPenumbra;
    u32 blocker_samples = kPcssDefaultBlockerSamples;
    u32 filter_samples = kPcssDefaultFilterSamples;
    f32 receiver_slope_bias = kPcssDefaultReceiverSlopeBias;
};

// Receiver-plane-aware bias. The surface normal is compared with the surface-to-light direction;
// grazing receivers get a larger depth offset, which removes acne without lifting contact shadows
// off their caster (the normal offset already handles the geometric contact). The result is in the
// same normalized light-space depth units as the shadow map.
[[nodiscard]] f32 pcss_receiver_plane_bias(f32 n_dot_l, f32 slope_bias, f32 depth_range);

// Deterministic Vogel spiral tap in the unit disk. `index` is in [0, count); the sequence is
// stable across calls, threads and platforms and never touches RNG state.
[[nodiscard]] Vec2 pcss_tap(u32 index, u32 count);

// One shadow-map lookup in light-space texels. Return the stored normalized light-space depth
// (1.0 means "no caster"). The callback must be pure for a given `user` pointer so the reference
// stays deterministic.
using PcssDepthLookup = f32 (*)(void* user, f32 offset_x, f32 offset_y);

struct PcssQuery {
    // Normalized receiver depth in the light's [0, 1] depth range, already normal-offset. This is
    // the value the shadow comparison would use without PCSS.
    f32 receiver_depth = 0.0f;
    // World size of one shadow-map texel for the cascade/page being sampled.
    f32 texel_world_size = 0.0f;
    // Full [0, 1] depth range in world metres. Used only to convert the receiver-plane bias from
    // metres into normalized light-space depth. A non-positive value disables the bias.
    f32 depth_range = 1.0f;
    // True when the receiver projects inside the cascade/page and the page is resident. Outside
    // or unmapped receivers are treated as fully lit.
    bool mapped = true;
    // Surface-to-light dot product used for the receiver-plane bias.
    f32 n_dot_l = 1.0f;
};

struct PcssResult {
    f32 visibility = 1.0f;
    f32 blocker_depth = 0.0f;
    f32 penumbra_texels = 0.0f;
    u32 blockers = 0;
    bool lit = true;
};

// Shadow comparison shared by the disabled PCSS path. Matches the comparison sampler convention:
// a receiver closer to the light than the stored caster depth is lit.
[[nodiscard]] f32 pcss_hard_visibility(f32 receiver_depth, f32 occluder_depth);

// Full reference. When `settings.enabled` is false this performs exactly one center lookup and
// returns the old hard test, so callers that only use it for validation see no behavior change.
[[nodiscard]] PcssResult pcss_shadow_cpu(const PcssQuery& query, const PcssSettings& settings,
                                         PcssDepthLookup lookup, void* user);

} // namespace whale::renderer
