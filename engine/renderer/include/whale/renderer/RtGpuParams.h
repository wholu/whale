#pragma once

// Shared GPU parameter blocks and small helpers for the ray-traced effect passes.
//
// The effect passes are split across several translation units (RtGpuScene, RtGpuShadows,
// RtGpuReflections, RtGpuComposite). This header is the only place they share state, so the
// std140 layouts live here once and the shader files declare the identical block.
//
// Layout rule: every block below is std140-compatible (vec4/mat4 only, no vec3 members), which is
// what `layout(std140) uniform` in GLSL expects. The static_asserts pin the offsets the shaders
// rely on; changing a member order without updating the assert and the shader breaks the build.

#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/rhi/Device.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace whale::renderer {

// Reads a compiled SPIR-V file. Returns an empty vector on failure; the caller logs and keeps its
// raster fallback.
[[nodiscard]] std::vector<u8> read_rt_binary(const std::filesystem::path& path);

// ---------------------------------------------------------------------------------------------
// Shadow pass
// ---------------------------------------------------------------------------------------------

struct RtGpuShadowParams {
    Mat4 inverse_view_projection{};
    f32 camera_position[4]{}; // xyz, frame index
    f32 sun_direction[4]{};   // xyz towards the light, w = cone angle
    f32 sun_color[4]{};       // rgb, unused
    f32 params0[4]{};         // x bias, y max distance, z sample slot, w sample count
    f32 params1[4]{};         // x mask, y strength, z width, w height
    f32 params2[4]{};         // x t_min, y enabled, z debug, w unused
};
static_assert(sizeof(RtGpuShadowParams) == 160, "shadow params size");
static_assert(offsetof(RtGpuShadowParams, camera_position) == 64, "shadow camera offset");
static_assert(offsetof(RtGpuShadowParams, sun_direction) == 80, "shadow sun direction offset");
static_assert(offsetof(RtGpuShadowParams, params0) == 112, "shadow params0 offset");

// ---------------------------------------------------------------------------------------------
// Reflection pass
// ---------------------------------------------------------------------------------------------

struct RtGpuReflectionParams {
    Mat4 inverse_view_projection{};
    f32 camera_position[4]{}; // xyz, frame index
    f32 params0[4]{};         // x max distance, y origin bias, z max roughness, w sample slot
    f32 params1[4]{};         // x mask, y sample count, z width, w height
    f32 params2[4]{};         // x intensity, y enabled, z debug, w fallback max lod
};
static_assert(sizeof(RtGpuReflectionParams) == 128, "reflection params size");
static_assert(offsetof(RtGpuReflectionParams, params0) == 80, "reflection params0 offset");

// ---------------------------------------------------------------------------------------------
// Composite pass
// ---------------------------------------------------------------------------------------------

struct RtGpuCompositeParams {
    f32 params0[4]{}; // x shadow strength, y reflection strength, z shadow active, w reflection active
    f32 params1[4]{}; // x debug view, y/z/w unused
};
static_assert(sizeof(RtGpuCompositeParams) == 32, "composite params size");

} // namespace whale::renderer
