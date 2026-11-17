#pragma once

// C1 cloth cape: the simulated cape and its debug overlay. The cape is simulated in character model
// space, pinned to the spine/hips palette, and its vertices are uploaded into the existing skinned draw
// path with an identity palette. Setup and both frame paths live here because the synchronous and
// asynchronous solvers must produce the same demo geometry.

#include "PbrCharacterDemo.h"
#include "PbrOptions.h"
#include "PbrSceneBuilder.h"
#include "PbrSceneContent.h"
#include "PbrSceneTypes.h"
#include "whale/renderer/GpuCloth.h"

#include <vector>

namespace whale::pbr_sample {

struct ClothDebugLine {
    u32 a = 0;
    u32 b = 0;
    Vec3 offset_a{};
    Vec3 offset_b{};
};

// Simulation state plus the meshes it feeds. `vertices` is kept on the CPU because the skinned draw path
// re-uploads deformed positions every frame.
struct ClothDemo {
    renderer::GpuClothSolver solver;
    bool gpu = false;
    bool async = false;
    bool ready = false;
    renderer::Mesh* mesh = nullptr;
    renderer::Mesh* debug_mesh = nullptr;
    std::vector<renderer::MeshVertex> vertices;
    std::vector<renderer::MeshVertex> debug_vertices;
    std::vector<ClothDebugLine> debug_lines;
    u32 spine_joint = 0;
    u32 hips_joint = 0;
    u32 head_joint = 0;
    Mat4 placement = Mat4::identity();
    // Frame cost and stats, reported by `--bench`.
    f64 total_ms = 0.0;
    u32 frames = 0;
    f32 dt = 1.0f / 60.0f;
    f32 max_stretch = 1.0f;
    f32 max_speed = 0.0f;
    u32 resets = 0;
    u32 record_failures = 0;
};

struct ClothSceneInputs {
    rhi::Device& device;
    const AssetPaths& paths;
    const Options& options;
    bool courtyard_scene = false;
    // The pins follow this rig, so the cape cannot exist without it.
    const CharacterDemo& character;
    SceneBuilder& builder;
    const MaterialContext& material_context;
    const ContentTextures& textures;
    std::vector<DrawItem>& draw_items;
};

// False when the cape mesh could not be built; the run continues without cloth, as the inline guard did.
[[nodiscard]] bool setup_cloth(const ClothSceneInputs& inputs, ClothDemo& cloth);

struct ClothFrameInputs {
    const Options& options;
    const std::vector<Mat4>& palette;
    f32 delta_time = 0.0f;
    f32 fixed_step = 1.0f / 60.0f;
    // Async path only: the cloth compute appends to the frame's own command list.
    rhi::CommandList* commands = nullptr;
    u64 frame_number = 0;
    // Upload needs a view direction to billboard the debug overlay lines; passed in so the renderer
    // camera type does not leak into this module.
    Vec3 view_dir{0.0f, 0.0f, 1.0f};
    Vec3 fallback_side{1.0f, 0.0f, 0.0f};
};

// Synchronous path: step the solver on the CPU/GPU-fenced solver and upload the result.
void step_cloth(const ClothFrameInputs& inputs, ClothDemo& cloth);

// Asynchronous path: record the compute, then upload whatever resolved this frame.
void record_cloth(const ClothFrameInputs& inputs, ClothDemo& cloth);

} // namespace whale::pbr_sample
