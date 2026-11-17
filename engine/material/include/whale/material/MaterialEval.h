#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/material/MaterialCompiler.h"

namespace whale::material {

// CPU-side surface inputs, matching the generated MaterialVertexInputs struct.
struct MaterialSampleInputs {
    Vec2 uv{0.0f, 0.0f};
    Vec3 normal{0.0f, 0.0f, 1.0f};
    Vec3 tangent{1.0f, 0.0f, 0.0f};
    Vec3 world_position{0.0f, 0.0f, 0.0f};
    Vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    Vec3 view_dir{0.0f, 0.0f, 1.0f};
    Vec4 uv_transform{0.0f, 0.0f, 1.0f, 1.0f};
};

struct MaterialCollectionValues {
    std::unordered_map<std::string, Vec4> scalars;
    std::unordered_map<std::string, Vec4> vectors;
};

struct MaterialParameterValues {
    std::unordered_map<std::string, Vec4> scalars;
    std::unordered_map<std::string, Vec4> vectors;
    std::unordered_map<u64, MaterialCollectionValues> collections;
};

// Texture name -> linear RGBA sample. Tests and previews supply a procedural lookup; the renderer
// path binds real textures instead.
using TextureSampler = std::function<Vec4(std::string_view, Vec2)>;

struct MaterialSurfaceValue {
    Vec3 base_color{1.0f, 1.0f, 1.0f};
    f32 metallic = 0.0f;
    f32 roughness = 1.0f;
    Vec3 normal{0.0f, 0.0f, 1.0f};
    Vec3 emissive{0.0f, 0.0f, 0.0f};
    f32 opacity = 1.0f;
    f32 ambient_occlusion = 1.0f;
    Vec3 world_position_offset{0.0f, 0.0f, 0.0f};
};

// Interprets a compiled plan with the same conversion and operation rules the source emitter
// uses. Missing parameters fall back to their authored defaults; missing textures read white.
[[nodiscard]] MaterialSurfaceValue evaluate_plan(const MaterialPlan& plan,
                                                 const MaterialSampleInputs& inputs,
                                                 const TextureSampler& sampler,
                                                 const MaterialParameterValues& values = {});

// Convenience for previews and tests: compiles then evaluates. On a failed compile the default
// surface is returned.
[[nodiscard]] MaterialSurfaceValue evaluate_material(const MaterialGraph& graph,
                                                     const MaterialCompileOptions& options,
                                                     const MaterialSampleInputs& inputs,
                                                     const TextureSampler& sampler,
                                                     const MaterialParameterValues& values = {});

} // namespace whale::material
