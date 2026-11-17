#pragma once

// Virtual-texturing scene content: the surface products, their residency models and the draw items that
// bind them. Kept apart from the frame because the feature is all-or-nothing: either every surface is
// created here or the run aborts before a single frame is recorded.

#include "PbrOptions.h"
#include "PbrSceneBuilder.h"
#include "PbrSceneContent.h"
#include "PbrSceneTypes.h"
#include "whale/renderer/VirtualTexture.h"

#include <memory>
#include <vector>

namespace whale::pbr_sample {

// One virtual surface: the residency model (page table, atlas, feedback pass) plus the rectangle its
// feedback pixels come from. They live together because the runtime is unusable without the plane.
struct VtexSurface {
    renderer::VirtualTexture runtime;
    renderer::VtexFeedbackPlane plane;
};

struct VtexSceneInputs {
    rhi::Device& device;
    const AssetPaths& paths;
    const Options& options;
    // Set 4, shared by every surface so the forward and deferred permutations stay layout compatible.
    const rhi::DescriptorSetLayout* vtex_layout = nullptr;
    // Written in place: the floor's existing item takes the product, the backdrop appends a new one.
    std::vector<DrawItem>& draw_items;
    usize floor_item = 0;
    const rhi::Texture* checker = nullptr;
    const ContentTextures& textures;
    SceneBuilder& builder;
    const MaterialContext& material_context;
    renderer::Mesh& plane_mesh;
};

// The surfaces own GPU page tables and atlases, so they must outlive the frame loop: the feedback
// dispatch, the debug pass and the option-off teardown all walk this list.
struct VtexScenes {
    std::vector<std::unique_ptr<VtexSurface>> surfaces;
    renderer::TextureHandle depth_handle = renderer::FrameGraph::kInvalid;
};

// Resolves the product (explicit file or cook manifest), creates one surface per enabled rectangle and
// binds the material. Returns false only after logging why; the caller then aborts the run.
[[nodiscard]] bool build_vtex_scenes(const VtexSceneInputs& inputs, VtexScenes& out);

} // namespace whale::pbr_sample
