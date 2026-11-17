// Local lights for the Glint surface cache: CPU ranking and packing.
//
// Device-free by design: `glint_pack_local_lights()` is the specification the shader loop mirrors, so
// the selection policy (which lights reach the radiosity solve, in which order, and what happens at
// the capacity boundary) is unit-tested without a GPU.

#include "whale/renderer/GlintLocalLights.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <vector>
#include <vector>

namespace whale::renderer {
namespace {

[[nodiscard]] bool finite_rgb(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

// A light earns a slot only if it can deliver irradiance: a finite position, a positive finite range
// and a positive finite intensity. Everything else is dropped rather than clamped, because a clamped
// zero still costs a slot and a slot is the scarce resource here.
[[nodiscard]] bool usable(const GlintWorldLight& light) {
    if (!finite_rgb(light.position) || !finite_rgb(light.color) || !finite_rgb(light.direction)) {
        return false;
    }
    return light.range > 0.0f && std::isfinite(light.range) && light.intensity > 0.0f &&
           std::isfinite(light.intensity);
}

} // namespace

f32 glint_local_light_reach_power(const GlintWorldLight& light) {
    if (!usable(light)) {
        return 0.0f;
    }
    // Irradiance at the range boundary is intensity / range^2, so intensity * range^2 is the reach
    // ordering: how bright a light is times how far that brightness still matters. The / 4 keeps the
    // value in the same order of magnitude as a surface's emitted power.
    return light.intensity * light.range * light.range * 0.25f;
}

GlintLocalLightWindow glint_local_light_window(u32 usable, u32 capacity, u64 frame_index) {
    GlintLocalLightWindow window;
    if (capacity == 0u || usable == 0u) {
        return window;
    }
    if (usable <= capacity) {
        // Fits: one window, unit compensation, no rotation. This is the pre-window behaviour and the
        // reason a scene that already fit in the block is byte-identical.
        window.count = usable;
        return window;
    }
    const u32 groups = (usable + capacity - 1u) / capacity;
    const u32 group = static_cast<u32>(frame_index % groups);
    window.offset = group * capacity;
    window.count = std::min(capacity, usable - window.offset);
    if (window.count == 0u) {
        // Defensive: a group index past the end can only come from an overflowing frame counter.
        window.offset = 0u;
        window.count = capacity;
    }
    window.scale = static_cast<f32>(usable) / static_cast<f32>(window.count);
    if (!std::isfinite(window.scale) || window.scale <= 0.0f) {
        window.scale = 1.0f;
    }
    return window;
}

u32 glint_pack_local_lights(std::span<const GlintWorldLight> lights, GlintLocalLightsGpu& out,
                            u64 frame_index, GlintLocalShadowConfig shadows) {
    out.count = 0;
    const GlintLocalShadowConfig shadow_policy = glint_local_shadow_clamp(shadows);
    const f32 shadow_flag = glint_local_shadow_flag(shadow_policy);
    std::vector<u32> ranked;
    ranked.reserve(lights.size());
    for (u32 index = 0; index < lights.size(); ++index) {
        if (usable(lights[index])) {
            ranked.push_back(index);
        }
    }
    if (ranked.empty()) {
        return 0u;
    }
    std::sort(ranked.begin(), ranked.end(), [&](u32 left, u32 right) {
        const f32 left_power = glint_local_light_reach_power(lights[left]);
        const f32 right_power = glint_local_light_reach_power(lights[right]);
        if (left_power != right_power) {
            return left_power > right_power;
        }
        // Stable tie-break on position, then on the input index. Two lights at the same spot with the
        // same power are interchangeable, but the order still has to be reproducible so a permuted
        // scene walk cannot change the image.
        const Vec3& a = lights[left].position;
        const Vec3& b = lights[right].position;
        if (a.x != b.x) {
            return a.x < b.x;
        }
        if (a.y != b.y) {
            return a.y < b.y;
        }
        if (a.z != b.z) {
            return a.z < b.z;
        }
        return left < right;
    });
    // The window is chosen on the usable count *before* truncation, so a scene with 100 lights still
    // rotates through all of them instead of always lighting the top 32.
    const GlintLocalLightWindow window = glint_local_light_window(
        static_cast<u32>(ranked.size()), kGlintLocalLightCapacity, frame_index);
    const u32 first = window.offset;
    const u32 packed_count = std::min(window.count, static_cast<u32>(ranked.size()));
    for (u32 slot = 0; slot < packed_count; ++slot) {
        const GlintWorldLight& source = lights[ranked[first + slot]];
        GlintLocalLight& packed = out.lights[slot];
        packed.position_range = {source.position.x, source.position.y, source.position.z,
                                 source.range};
        packed.color_intensity = {source.color.x, source.color.y, source.color.z,
                                  source.intensity};
        const bool spot = source.spot;
        Vec3 axis = source.direction;
        const f32 axis_length =
            std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);
        if (!(axis_length > 1.0e-6f) || !std::isfinite(axis_length)) {
            // A spot with a zero axis would light nothing; point it down so the failure is visible as
            // a wrong pool of light instead of a silently dead light.
            axis = Vec3{0.0f, -1.0f, 0.0f};
        } else {
            axis = Vec3{axis.x / axis_length, axis.y / axis_length, axis.z / axis_length};
        }
        packed.direction_kind = {axis.x, axis.y, axis.z, spot ? 1.0f : 0.0f};
        f32 inner = std::isfinite(source.inner_cos) ? source.inner_cos : 1.0f;
        f32 outer = std::isfinite(source.outer_cos) ? source.outer_cos : -1.0f;
        inner = std::clamp(inner, -1.0f, 1.0f);
        outer = std::clamp(outer, -1.0f, 1.0f);
        if (outer > inner) {
            std::swap(inner, outer);
        }
        // The shadow fields ride in the cone's unused lanes, so enabling the rays costs no bytes and
        // a disabled policy writes the same zeros the pre-shadow build wrote.
        packed.cone = {inner, outer, shadow_flag,
                       shadow_policy.enabled ? kGlintLocalShadowEndBias : 0.0f};
    }
    out.count = packed_count;
    out.padding[0] = std::bit_cast<u32>(window.scale);
    out.padding[1] = first;
    out.padding[2] = static_cast<u32>(ranked.size());
    return out.count;
}

} // namespace whale::renderer
