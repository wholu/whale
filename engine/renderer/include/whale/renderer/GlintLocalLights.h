#pragma once

// Local lights for the Glint surface cache (GIP-5).
//
// Until this lane the surface cache only knew the sun: `glint_surface_light.comp` writes
// `sun_color * max(dot(N, L), 0)` and the probe gather re-adds the same sun term at every hit. Local
// lights, including the Lux emissive proxies of lane D2, therefore lit the GBuffer directly but never
// bounced: a lamp inside an alcove brightened the wall it faced and nothing else, and a glowing panel
// contributed no indirect light at all.
//
// This module is the CPU half: it ranks the scene's local lights by how much surface they can reach
// and packs a bounded, deterministic block for the GPU. The contract:
//
//   * The block has a fixed capacity. Ranking is by *reach-weighted power*
//     `intensity * range^2 / 4` (the solid-angle-weighted irradiance a light can deliver at its range
//     boundary scales this way), so a bright short-range lamp does not evict a large soft source that
//     lights the whole room.
//   * Ranking is stable and order independent: equal power falls back to position, then to the input
//     index, so a permuted scene walk produces the same block and the same image.
//   * Non-finite, zero-range and zero-intensity lights are dropped. A light that cannot deliver
//     irradiance must not spend a slot.
//   * The packed block is plain std430, no pointers, so it can go straight into a uniform buffer.
//   * The block holds a *window* over the ranked list, not always its head. A scene with more than
//     32 lights used to lose everything past the cut for the whole session: a lamp that ranked 33rd
//     never bounced, no matter how still the camera was. The window now rotates once per frame and
//     the block carries a compensation factor, so every light contributes on some frame and the
//     atlas history averages the rotations back into the full sum. While the usable count fits the
//     capacity the window is the whole list at unit compensation, which is the byte-identical
//     pre-window behaviour.
//
// Nothing here touches a device, which is what lets the ranking be unit-tested exactly.

#include "whale/math/Vec.h"
#include "whale/renderer/GlintLocalShadows.h"

#include <array>
#include <cstdint>
#include <span>

namespace whale::renderer {

// Capacity of the packed block. 32 keeps the uniform buffer at 1.5 KiB, which every desktop device
// supports as a uniform range, and is far more than the light count a radiosity solve can resolve
// per frame anyway.
inline constexpr u32 kGlintLocalLightCapacity = 32;

// One light as the caller describes it, in world space (the surface cache is a world-space structure).
struct GlintWorldLight {
    Vec3 position{};
    Vec3 color{1.0f, 1.0f, 1.0f};
    // Only read when `spot` is true: the axis the cone points down, from the light into the scene.
    Vec3 direction{0.0f, -1.0f, 0.0f};
    f32 range = 0.0f;
    f32 intensity = 0.0f;
    // Cosine of the inner and outer half-angles. Clamped and ordered before packing.
    f32 inner_cos = 1.0f;
    f32 outer_cos = -1.0f;
    bool spot = false;
};

// One packed light, 64 bytes, std430-compatible.
struct GlintLocalLight {
    std::array<f32, 4> position_range{};  // xyz world position, w range
    std::array<f32, 4> color_intensity{}; // rgb linear colour, w intensity
    std::array<f32, 4> direction_kind{};  // xyz cone axis, w 0 point / 1 spot
    // x cos(inner), y cos(outer), z shadow flag (1 = the solve may trace a shadow ray for this light),
    // w end bias in metres. Zero z keeps the pre-shadow behaviour exactly.
    std::array<f32, 4> cone{};
};
static_assert(sizeof(GlintLocalLight) == 64, "GlintLocalLight must stay 64 bytes");

// The GPU block: a count followed by the packed lights. std140-compatible as a uniform block because
// the array stride (64) is a multiple of 16.
struct GlintLocalLightsGpu {
    u32 count = 0;
    // x = float bit pattern of the window's energy compensation (1.0 when the window covers every
    // usable light), y = first rank the window starts at, z = usable light count including the ranks
    // outside the window. The shader multiplies the summed irradiance by x, so a rotated window
    // still deposits the whole scene's energy on average.
    std::array<u32, 3> padding{};
    std::array<GlintLocalLight, kGlintLocalLightCapacity> lights{};
};
static_assert(sizeof(GlintLocalLightsGpu) == 16 + 64 * kGlintLocalLightCapacity,
              "GlintLocalLightsGpu layout changed; the shader block in glint_surface.glsl must match");

// Reach-weighted power. Public so tests and callers can reason about the ranking without packing.
[[nodiscard]] f32 glint_local_light_reach_power(const GlintWorldLight& light);

// One frame's slice of the ranked list. `offset` is the first rank it covers, `count` how many
// lights it holds, `scale` the energy compensation (usable / count).
struct GlintLocalLightWindow {
    u32 offset = 0;
    u32 count = 0;
    f32 scale = 1.0f;
};

// Slice of the ranked list frame `frame_index` sees. `usable` is the number of lights that survived
// ranking. For `usable <= capacity` the window is the whole list at unit scale, which is what keeps
// scenes that fit inside the block byte-identical to the pre-window build. Beyond that the window is
// `capacity` lights wide and advances one window per frame, wrapping at the end; the last window may
// be short, and the compensation is always `usable / count` so the expected sum over the rotation is
// the full ranked sum.
[[nodiscard]] GlintLocalLightWindow glint_local_light_window(u32 usable, u32 capacity,
                                                            u64 frame_index);

// Ranks `lights` and fills `out` with the window frame `frame_index` sees. Returns `out.count`.
// Lights that cannot contribute are skipped. `shadows` decides whether the solve may trace a shadow
// ray per light; the default (disabled) leaves the block's shadow fields at zero, which is the
// byte-identical pre-shadow behaviour.
[[nodiscard]] u32 glint_pack_local_lights(std::span<const GlintWorldLight> lights,
                                          GlintLocalLightsGpu& out, u64 frame_index = 0,
                                          GlintLocalShadowConfig shadows = {});

} // namespace whale::renderer
