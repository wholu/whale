#pragma once

// Demo-only scene content that used to sit inline in `main.cpp`: the T1 ghost sweep, the R11b
// dynamic-occluder wall, the 24-patch colour chart, the courtyard, the Lamina-lite studio and the
// optional 1M-triangle Strata stress mesh.
//
// Each demo owns the state its frame update needs, so the sample does not keep a flat `ghost_x` /
// `strata_demo_wall_previous_x` pair next to five hundred other locals. Creation and update stay in
// the same translation unit because they share those constants: a speed change must not be able to
// drift from the travel clamp that consumes it. The scene builders take the frame's factories rather
// than the frame, so a builder cannot reach past what it needs.
//
// Extracted verbatim from samples/pbr/main.cpp (module-layout split): the field values, the sweep
// arithmetic and the draw-item writes are copied, not re-derived.

#include "PbrOptions.h"
#include "PbrSceneBuilder.h"
#include "PbrSceneContent.h"
#include "PbrSceneTypes.h"
#include "PbrTextures.h"
#include "whale/renderer/LayeredMaterial.h"
#include "whale/renderer/Material.h"
#include "whale/renderer/Mesh.h"

#include <array>
#include <vector>

namespace whale::pbr_sample {

// The meshes the built-in scenes reuse. A group because `box_vertices` without `box_indices` is not a
// mesh, and a builder that took them as separate parameters could mix two of them up and still
// compile.
struct ProceduralMeshes {
    renderer::Mesh& box;
    const std::vector<renderer::MeshVertex>& box_vertices;
    const std::vector<u32>& box_indices;
    const std::vector<renderer::Submesh>& box_submeshes;

    renderer::Mesh& sphere;
    const std::vector<renderer::MeshVertex>& sphere_vertices;
    const std::vector<u32>& sphere_indices;
    const std::vector<renderer::Submesh>& sphere_submeshes;

    renderer::Mesh& plane;
    renderer::Mesh& chart;
};

// What every demo builder below needs from the frame. A struct rather than a parameter list: the
// material factory alone takes two objects, and the demo scenes all want the same procedural meshes.
struct DemoSceneContext {
    rhi::Device& device;
    TextureStore& texture_store;
    const AssetPaths& paths;
    SceneBuilder& builder;
    const MaterialContext& material_context;
    const ContentTextures& textures;
    const StrataFactory& strata;
    // The same factory with the importer's skinned hint, for a mesh whose joints are all zero but
    // whose page product still needs a joint stream (the courtyard rig).
    const StrataHintFactory& strata_hint;
    const Options& options;
    std::vector<DrawItem>& items;
    const ProceduralMeshes& meshes;
    // True only when the Strata cluster path is live; the R11b demo is meaningless without it.
    bool strata_enabled = false;
};

// T1: a saturated emissive box (or thin rod) that sweeps across the view at a fixed speed, so the
// ghosting gate has exactly one strongly red object to measure history bleed on.
struct GhostSweep {
    bool active = false;
    // Thin-geometry velocity dropout: the rod reports zero velocity on purpose.
    bool thin = false;
    renderer::Material* material = nullptr;
    renderer::MaterialUniforms uniforms{};
    Vec3 scale{1.0f, 1.0f, 1.0f};
    f32 x = -2.2f;
    f32 previous_x = -2.2f;
    f32 speed = 0.075f;
    u32 draw_index = 0;
};

// R11b: a wall that sweeps in front of a grid of Strata boxes. One material per frame slot, because
// `Material` owns a single host-visible uniform buffer and the CPU may run ahead of the GPU.
struct StrataHzbDemo {
    bool active = false;
    std::array<renderer::Material*, kMaxFramesInFlight> wall_materials{};
    renderer::MaterialUniforms wall_uniforms{};
    u32 wall_item = 0;
    f32 previous_wall_x = -1.7f;
};

// Appends the ghost sweep's draw item. Returns an inactive sweep when the demo is off.
GhostSweep append_ghost_sweep(const DemoSceneContext& context);
// Appends the wall and its target box grid. Returns an inactive demo when Strata is off or the
// material was refused.
StrataHzbDemo append_strata_hzb_demo(const DemoSceneContext& context);
// Appends the 24 patches. Pure emission, so a captured centre is exactly tonemap(patch*exposure).
void append_color_chart(const DemoSceneContext& context);
// Appends the courtyard's per-material submeshes. `courtyard_look` enables the hero look-dev
// corrections (flipped stone normals are applied by the caller, this keeps the material response).
void append_courtyard(const DemoSceneContext& context, bool courtyard_look);
// Appends the Lamina-lite studio: a neutral floor plus four layered spheres. The layered records go
// into `library`, which the caller uploads once for the lighting pass.
void append_lamina_scene(const DemoSceneContext& context, renderer::LayeredMaterialLibrary& library);
// Appends the optional 1M-triangle Strata stress mesh. `checker` is the shared floor texture; a null
// checker falls back to white.
void append_strata_stress_mesh(const DemoSceneContext& context, const rhi::Texture* checker);

// Per-frame updates. Both are deterministic: they depend on the rendered frame index only.
void update_ghost_sweep(GhostSweep& ghost, u64 rendered_frames, std::vector<DrawItem>& items);
void update_strata_hzb_demo(StrataHzbDemo& demo, u64 rendered_frames, const rhi::Device& device,
                            std::vector<DrawItem>& items);

} // namespace whale::pbr_sample
