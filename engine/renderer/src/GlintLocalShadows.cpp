// Selective shadow rays for the Glint local lights. See the header for the contract; this file is the
// device-free specification the shader in glint_surface.glsl mirrors.

#include "whale/renderer/GlintLocalShadows.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

[[nodiscard]] bool finite_vec(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

} // namespace

GlintLocalShadowConfig glint_local_shadow_clamp(GlintLocalShadowConfig config) {
    if (!config.enabled) {
        // A disabled config normalises to "no budget" so nothing downstream can accidentally trace.
        config.max_traced = 0u;
        config.relative_threshold = 0.0f;
        return config;
    }
    if (config.max_traced == 0u || config.max_traced > kGlintLocalShadowMaxTraced) {
        config.max_traced = config.max_traced == 0u ? 1u : kGlintLocalShadowMaxTraced;
    }
    if (!std::isfinite(config.relative_threshold)) {
        config.relative_threshold = 0.0f;
    }
    config.relative_threshold = std::clamp(config.relative_threshold, 0.0f, 1.0f);
    return config;
}

f32 glint_local_shadow_flag(const GlintLocalShadowConfig& config) {
    return glint_local_shadow_clamp(config).enabled ? 1.0f : 0.0f;
}

GlintLocalShadowRay glint_local_shadow_ray(const Vec3& position, const Vec3& light_position,
                                          const GlintLocalShadowConfig& config, u32 budget_left,
                                          f32 irradiance, f32 strongest) {
    GlintLocalShadowRay ray;
    const GlintLocalShadowConfig clamped = glint_local_shadow_clamp(config);
    if (!clamped.enabled || budget_left == 0u) {
        return ray;
    }
    if (!finite_vec(position) || !finite_vec(light_position)) {
        return ray;
    }
    const Vec3 to_light = light_position - position;
    const f32 distance_to_light = length(to_light);
    // The relative threshold only ever *removes* traces. A light that is already negligible next to
    // the texel's strongest light cannot move the result enough to pay for a visibility test.
    if (clamped.relative_threshold > 0.0f) {
        const f32 reference = std::isfinite(strongest) ? strongest : 0.0f;
        if (!std::isfinite(irradiance) || irradiance <= 0.0f ||
            irradiance < reference * clamped.relative_threshold) {
            return ray;
        }
    }
    // Shorten at both ends. The remaining length must stay positive: a light inside the start bias
    // is a degenerate query (the texel is effectively on the light) and must not trace.
    const f32 length = distance_to_light - kGlintLocalShadowStartBias - kGlintLocalShadowEndBias;
    if (!(distance_to_light > 0.0f) || !(length > 1.0e-4f)) {
        return ray;
    }
    const Vec3 direction{to_light.x / distance_to_light, to_light.y / distance_to_light,
                         to_light.z / distance_to_light};
    ray.trace = true;
    ray.direction = direction;
    ray.origin = Vec3{position.x + direction.x * kGlintLocalShadowStartBias,
                      position.y + direction.y * kGlintLocalShadowStartBias,
                      position.z + direction.z * kGlintLocalShadowStartBias};
    ray.distance = length;
    return ray;
}

} // namespace whale::renderer
