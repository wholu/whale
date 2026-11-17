#pragma once

#include "whale/renderer/LightmapBake.h"

namespace whale::renderer::detail {

inline constexpr f32 kLightmapPi = 3.14159265358979323846f;
inline constexpr f32 kLightmapLargeDistance = 1.0e30f;

struct LightmapBasis {
    Vec3 tangent{1.0f, 0.0f, 0.0f};
    Vec3 bitangent{0.0f, 0.0f, 1.0f};
    Vec3 normal{0.0f, 1.0f, 0.0f};
};

[[nodiscard]] LightmapBasis make_lightmap_basis(const Vec3& normal);

// Deterministic splitmix64 stream. The bake owns the seed derivation so a fixed seed and texel
// index always produce the same hemisphere sequence.
struct LightmapRng {
    u64 state = 0;

    explicit LightmapRng(u64 seed) : state(seed) {}
    [[nodiscard]] u64 next_u64();
    [[nodiscard]] f32 next_f32();
};

[[nodiscard]] u64 lightmap_sample_seed(u64 seed, u32 texel, u32 sample);

// Shared direct-light evaluation. When `direction_sum` and `luminance_sum` are non-null they
// accumulate the luminance-weighted incoming direction for the SH payload.
[[nodiscard]] Vec3 evaluate_lightmap_direct_directional(
    std::span<const LightmapBakeLight> lights, const Vec3& position, const Vec3& normal,
    const LightmapRayTracer& tracer, f32 ray_bias, bool include_stationary,
    Vec3* direction_sum, f32* luminance_sum);

} // namespace whale::renderer::detail
