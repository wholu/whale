// Second-bounce radiosity CPU reference (glint-bounce2, stage 1 of the layered GI lane).
//
// The shipping GPU path lives in shaders/glsl/glint_surface_bounce2.comp; the functions here are
// the specification it mirrors and the energy gate the unit tests check. Nothing in this file
// allocates GPU state, so it runs on a machine without ray tracing or Vulkan.

#include "whale/renderer/GlintSurfaces.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

[[nodiscard]] bool finite_rgb(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] Vec3 clamp_rgb(const Vec3& value, f32 low, f32 high) {
    return Vec3{std::clamp(value.x, low, high), std::clamp(value.y, low, high),
                std::clamp(value.z, low, high)};
}

} // namespace

f32 glint_clamp_bounce2_gain(f32 gain) {
    // NaN maps to the default so a bad parse cannot silently disable or amplify the term. An
    // out-of-range value is clamped, never wrapped, so the geometric series stays bounded.
    if (!std::isfinite(gain)) {
        return kGlintBounce2DefaultGain;
    }
    return std::clamp(gain, 0.0f, kGlintBounce2MaxGain);
}

// Note on where the gain is applied: the GPU pass writes the second generation at unit gain and
// glint_sample_indirect_total adds `first + gain * second`. This function takes the gain so a caller
// can fold it in early, and returns exactly what that consumer would add for the same inputs.
Vec3 glint_bounce2_irradiance(const Vec3& first_generation_e, const Vec3& albedo, f32 gain,
                              f32 max_radiance) {
    const f32 g = glint_clamp_bounce2_gain(gain);
    if (g <= 0.0f) {
        return Vec3{};
    }
    if (!finite_rgb(first_generation_e) || !finite_rgb(albedo)) {
        // A non-finite input is a miss, not a bright bounce: contribute nothing so the total falls
        // back to the first generation.
        return Vec3{};
    }
    const Vec3 first = clamp_rgb(first_generation_e, 0.0f, max_radiance);
    const Vec3 surface = clamp_rgb(albedo, 0.0f, 1.0f);
    const Vec3 second{g * first.x * surface.x, g * first.y * surface.y, g * first.z * surface.z};
    // The firefly clamp makes the injected energy bounded for every gain in [0, 1].
    return clamp_rgb(second, 0.0f, max_radiance);
}

Vec3 glint_indirect_total(const Vec3& first_generation_e, const Vec3& second_generation_e,
                          f32 gain, f32 max_radiance) {
    const f32 g = glint_clamp_bounce2_gain(gain);
    if (g <= 0.0f || !finite_rgb(second_generation_e)) {
        // Disabled or a corrupt second generation: return the first generation untouched. This is
        // what keeps the flag-off path identical to the single-generation build.
        return finite_rgb(first_generation_e) ? clamp_rgb(first_generation_e, 0.0f, max_radiance)
                                              : Vec3{};
    }
    if (!finite_rgb(first_generation_e)) {
        return clamp_rgb(second_generation_e, 0.0f, max_radiance);
    }
    const Vec3 first = clamp_rgb(first_generation_e, 0.0f, max_radiance);
    const Vec3 second = clamp_rgb(second_generation_e, 0.0f, max_radiance);
    const Vec3 total{first.x + g * second.x, first.y + g * second.y, first.z + g * second.z};
    return clamp_rgb(total, 0.0f, max_radiance);
}

} // namespace whale::renderer
