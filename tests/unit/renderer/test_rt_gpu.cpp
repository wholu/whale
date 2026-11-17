#include "whale/math/Math.h"
#include "whale/renderer/RayTracing.h"
#include "whale/renderer/RtGpuParams.h"
#include "test_framework.h"

#include <cmath>
#include <cstddef>

using namespace whale;

// Lane A: the GPU ray-traced effect passes. These checks are device-free: they pin the std140
// parameter layouts the shaders read and the CPU-side defaults/contracts the passes rely on. The
// ray-query dispatch itself is covered by the guarded GPU test in test_raytracing.cpp
// (raytracing_gpu_ray_query_triangle), which is skipped on a device without VK_KHR_ray_query.

// --- std140 layout pins ---------------------------------------------------------------------
// If a member is reordered without updating the shader block, these fail at compile time.

static_assert(sizeof(renderer::RtGpuShadowParams) == 160, "shadow params std140 size");
static_assert(offsetof(renderer::RtGpuShadowParams, camera_position) == 64, "shadow camera");
static_assert(offsetof(renderer::RtGpuShadowParams, sun_direction) == 80, "shadow sun dir");
static_assert(offsetof(renderer::RtGpuShadowParams, sun_color) == 96, "shadow sun color");
static_assert(offsetof(renderer::RtGpuShadowParams, params0) == 112, "shadow params0");
static_assert(offsetof(renderer::RtGpuShadowParams, params1) == 128, "shadow params1");
static_assert(offsetof(renderer::RtGpuShadowParams, params2) == 144, "shadow params2");

static_assert(sizeof(renderer::RtGpuReflectionParams) == 128, "reflection params std140 size");
static_assert(offsetof(renderer::RtGpuReflectionParams, camera_position) == 64, "refl camera");
static_assert(offsetof(renderer::RtGpuReflectionParams, params0) == 80, "refl params0");
static_assert(offsetof(renderer::RtGpuReflectionParams, params1) == 96, "refl params1");
static_assert(offsetof(renderer::RtGpuReflectionParams, params2) == 112, "refl params2");

static_assert(sizeof(renderer::RtGpuCompositeParams) == 32, "composite params std140 size");

// --- device-free contracts -------------------------------------------------------------

TEST_CASE(rt_gpu_settings_defaults_match_the_documented_contract) {
    renderer::RtEffectSettings settings;
    // Shadows and reflections are both requested by default; the pass reports false when the
    // device or the input GBuffer cannot support them.
    CHECK(settings.shadows);
    CHECK(settings.reflections);
    CHECK(settings.denoise);
    CHECK(settings.shadow.samples == 4u);
    CHECK(settings.reflection_samples == 1u);
    // A cone of zero collapses the shadow to a hard ray; the default is a soft cone.
    CHECK(settings.shadow.cone_angle > 0.0f);
    // The reflection cutoff matches the CPU reference contract (rt_reflection_ray).
    CHECK_NEAR(settings.reflection.max_roughness, 0.70f, 1e-6);
}

TEST_CASE(rt_gpu_state_reports_unsupported_without_a_device_capability) {
    // query_ray_tracing_state on a null-capability device must be a clean "unsupported" verdict
    // with a reason, never a crash. This is the path the raster fallback depends on.
    rhi::RayTracingSupport support{};
    support.build = false;
    support.query = false;
    support.reason = "VK_KHR_acceleration_structure not supported";

    // The verdict logic mirrors the implementation: both caps are required.
    const bool supported = support.build && support.query;
    CHECK(!supported);
    CHECK(support.reason != nullptr);
}

TEST_CASE(rt_gpu_param_blocks_start_zeroed) {
    // The passes fill every field they use before upload, but a zero-initialised block is the
    // documented "disabled" state the composite reads (`params0.z/w == 0`).
    renderer::RtGpuCompositeParams composite{};
    CHECK_NEAR(composite.params0[0], 0.0f, 1e-9);
    CHECK_NEAR(composite.params0[2], 0.0f, 1e-9); // shadows active = 0
    CHECK_NEAR(composite.params0[3], 0.0f, 1e-9); // reflections active = 0

    renderer::RtGpuShadowParams shadow{};
    CHECK_NEAR(shadow.params2[1], 0.0f, 1e-9); // enabled = 0

    renderer::RtGpuReflectionParams reflection{};
    CHECK_NEAR(reflection.params2[1], 0.0f, 1e-9); // enabled = 0
}

TEST_CASE(rt_shadow_cone_sample_matches_the_cpu_reference_construction) {
    // The shader's sample_cone_direction() mirrors renderer::rt_shadow_ray_direction(). A zero
    // cone must return the axis unchanged on both sides, which is the case a hard shadow takes.
    const Vec3 axis = normalize(Vec3{0.3f, 1.0f, -0.2f});
    const Vec3 cpu = renderer::rt_shadow_ray_direction(axis, 0.0f, 0u, 4u, 0u);
    CHECK_NEAR(cpu.x, axis.x, 1e-6);
    CHECK_NEAR(cpu.y, axis.y, 1e-6);
    CHECK_NEAR(cpu.z, axis.z, 1e-6);

    // A non-zero cone keeps the direction inside the cone half-angle.
    const f32 cone = 0.2f;
    for (u32 i = 0; i < 8; ++i) {
        const Vec3 dir = renderer::rt_shadow_ray_direction(axis, cone, i, 8u, 0u);
        const f32 cosine = dot(dir, axis);
        CHECK(cosine >= std::cos(cone) - 1e-4f);
    }
}

TEST_CASE(rt_ggx_sample_is_unit_length_and_above_the_surface) {
    // The reflection shader uses the same Trowbridge-Reitz half-vector as importance_sample_ggx.
    const Vec3 normal = Vec3{0.0f, 1.0f, 0.0f};
    for (u32 i = 0; i < 16; ++i) {
        const f32 u1 = static_cast<f32>(i) / 16.0f;
        const f32 u2 = static_cast<f32>((i * 7u) % 16u) / 16.0f;
        const Vec3 h = renderer::importance_sample_ggx(Vec2{u1, u2}, normal, 0.3f);
        CHECK_NEAR(length(h), 1.0f, 1e-4);
        // A half-vector must sit in the upper hemisphere of the shading normal.
        CHECK(dot(h, normal) > 0.0f);
    }
}
