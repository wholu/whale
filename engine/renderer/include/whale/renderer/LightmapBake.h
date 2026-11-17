#pragma once

#include "whale/math/Vec.h"
#include "whale/renderer/Lightmap.h"

#include <atomic>
#include <optional>
#include <span>
#include <vector>

namespace whale::renderer {

enum class LightmapLightType : u32 {
    Directional = 0,
    Point = 1,
    Spot = 2,
};

struct LightmapBakeTriangle {
    Vec3 position[3]{};
    Vec3 normal[3]{};
    // Lightmap UV in atlas space, [0, 1]. The caller has already applied the chart transform.
    Vec2 uv[3]{};
};

struct LightmapBakeLight {
    LightmapMobility mobility = LightmapMobility::Static;
    LightmapLightType type = LightmapLightType::Directional;
    // Direction the light travels (surface-to-light is -direction) for directional/spot lights.
    Vec3 direction{0.0f, -1.0f, 0.0f};
    Vec3 position{};
    Vec3 color{1.0f, 1.0f, 1.0f};
    // Directional: irradiance scale. Point/spot: luminous intensity scale before the inverse
    // square falloff.
    f32 intensity = 1.0f;
    f32 range = 10.0f;
    f32 cos_inner = 0.9f;
    f32 cos_outer = 0.7f;
};

struct LightmapBakeHit {
    Vec3 position{};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    Vec3 albedo{0.5f, 0.5f, 0.5f};
};

// The baker only needs visibility plus the first hit's material. A BVH/SDF implementation lives
// with the caller, so the bake stays renderer-independent and testable.
class LightmapRayTracer {
public:
    virtual ~LightmapRayTracer() = default;
    [[nodiscard]] virtual std::optional<LightmapBakeHit>
    trace(const Vec3& origin, const Vec3& direction, f32 max_distance) const = 0;
};

struct LightmapBakeSettings {
    u32 width = 0;
    u32 height = 0;
    u32 samples = 64;
    // One diffuse bounce is implemented; values above 1 are clamped to 1.
    u32 bounces = 1;
    // Incident irradiance from the sky for an escaping cosine-weighted ray.
    Vec3 sky_irradiance{};
    u32 seed = 1;
    f32 ray_bias = 0.002f;
    // Copies covered texels into the surrounding uncovered gutter so bilinear filtering at a
    // chart edge does not blend toward black. Zero keeps the raw coverage mask.
    u32 dilation = 2;
    bool bake_direct = true;
    bool bake_indirect = true;
};

struct LightmapBakeOutput {
    u32 width = 0;
    u32 height = 0;
    u32 sample_count = 0;
    // Row-major, width * height entries. Incident diffuse irradiance (E, not E/pi).
    std::vector<Vec3> irradiance;
    std::vector<Vec4> sh;
    std::vector<u8> coverage;
    std::vector<u32> triangle_index;
    static constexpr u32 kNoTriangle = ~0u;
};

// Evaluates direct lighting from static lights. Stationary direct lighting is included only when
// `include_stationary` is true, which is the bounce-gather case; the primary texel leaves
// stationary direct light to the dynamic renderer.
[[nodiscard]] Vec3 evaluate_lightmap_direct(std::span<const LightmapBakeLight> lights,
                                            const Vec3& position, const Vec3& normal,
                                            const LightmapRayTracer& tracer, f32 ray_bias,
                                            bool include_stationary = false);

// Rasterises UV triangles to texel centres, evaluates direct + one-bounce diffuse, and writes
// the irradiance, directionality SH, coverage and source-triangle fields.
[[nodiscard]] LightmapBakeOutput bake_lightmap(std::span<const LightmapBakeTriangle> triangles,
                                               std::span<const LightmapBakeLight> lights,
                                               const LightmapRayTracer& tracer,
                                               const LightmapBakeSettings& settings);

} // namespace whale::renderer
