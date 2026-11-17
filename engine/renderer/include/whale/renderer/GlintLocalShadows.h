#pragma once

// Selective shadow rays for the Glint local lights (GIP-5 follow-up).
//
// GIP-5 evaluates local lights in the radiosity solve with **no** visibility test. The reason was
// sound at the time: the Lux emissive proxies of lane D2 are built from the scene's own boxes, so the
// panel a proxy represents would occlude its own light for every texel on itself - the classic
// self-shadow failure, and it would have extinguished every emissive surface in the solve. The cost of
// that choice is a leak: a lamp in the next room bounces through a thin wall, because nothing tests
// whether the light can actually see the texel.
//
// This module adds the test back without reintroducing the self-shadow, using two rules:
//
//   * **Shorten the ray at both ends.** It starts `start_bias` along the light direction and stops
//     `end_bias` short of the light, so the ray never enters the emitter's own proxy box. A wall
//     between the two still intersects the shortened segment, which is the whole point.
//   * **Budget.** At most `max_traced` rays per texel, because a full 32-light loop times every card
//     texel is far more traces than the solve can pay for. The packed block is rank ordered, so the
//     caller traces the strongest lights first and stops.
//
// The decision is device free and deterministic: same light, same texel, same answer. That is what
// makes it unit-testable, and it is why the shader mirrors the same arithmetic instead of inventing
// its own.
//
// Off state: `GlintLocalShadowConfig::enabled == false` makes every query report `trace == false` and
// leaves the packed block's shadow fields at zero, so the shader's branch is never taken and the frame
// is byte-identical to the pre-shadow build.

#include "whale/math/Vec.h"

#include <cstdint>

namespace whale::renderer {

// Per-texel ray budget. Mirrors GLINT_LOCAL_SHADOW_MAX_TRACED in glint_surface.glsl.
inline constexpr u32 kGlintLocalShadowMaxTraced = 8u;
// Ray offsets in metres. 2 cm is larger than the proxy box offset the Lux emissive lane uses
// (`EmissiveProxyConfig::normal_offset`), which is what keeps the emitter out of its own ray.
inline constexpr f32 kGlintLocalShadowStartBias = 0.02f;
inline constexpr f32 kGlintLocalShadowEndBias = 0.02f;

struct GlintLocalShadowConfig {
    bool enabled = false;
    // Rays per texel. Clamped to [1, kGlintLocalShadowMaxTraced] when enabled: zero would mean
    // "enabled but silently does nothing", which reads like a broken flag in a capture.
    u32 max_traced = kGlintLocalShadowMaxTraced;
    // Skip a ray whose light cannot deliver more than this fraction of the texel's strongest local
    // light. 0 traces every light that survives the geometric test.
    f32 relative_threshold = 0.0f;
};

// One shadow query for one (light, texel) pair.
struct GlintLocalShadowRay {
    // False when the query is disabled, the geometry is degenerate, or the budget is spent.
    bool trace = false;
    Vec3 origin{};
    Vec3 direction{};
    f32 distance = 0.0f;
};

// Clamps a config into the supported range. Non-finite values fall back to the defaults rather than
// poisoning the packed block.
[[nodiscard]] GlintLocalShadowConfig glint_local_shadow_clamp(GlintLocalShadowConfig config);

// Value written into `GlintLocalLight::cone[2]`: 1 when the shader must trace, 0 when it must not.
[[nodiscard]] f32 glint_local_shadow_flag(const GlintLocalShadowConfig& config);

// Decides one query.
//
// `irradiance` is the unshadowed contribution the caller already computed for this light and texel,
// `strongest` the largest such contribution in the same texel's loop. Both are used only by the
// relative threshold; pass 1.0 and 0.0 to ignore it.
[[nodiscard]] GlintLocalShadowRay glint_local_shadow_ray(const Vec3& position, const Vec3& light_position,
                                                        const GlintLocalShadowConfig& config,
                                                        u32 budget_left, f32 irradiance,
                                                        f32 strongest);

} // namespace whale::renderer
