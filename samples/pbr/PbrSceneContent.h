#pragma once

// Scene content builders that used to sit inline in `main.cpp`.
//
// A content builder is small on purpose: it appends items to the draw list and owns nothing. It takes the
// material factory's context rather than the frame, so a builder cannot reach past what it needs, and it takes
// the strata factory as a callable because cooking a cluster table is a property of the frame (modules,
// cullers), not of the content.

#include "PbrOptions.h"
#include "PbrSceneBuilder.h"
#include "PbrSceneTypes.h"
#include "strata/StrataCuller.h"

#include <functional>
#include <vector>

namespace whale::pbr_sample {

// The four fallback textures every procedural material needs. Named as a group because a material that mixes
// them up (a normal map where the ORM belongs) still renders, which is exactly the kind of mistake a struct
// per call would not catch either - but it at least makes the set visible at the call site.
struct ContentTextures {
    const rhi::Texture* white_srgb = nullptr;
    const rhi::Texture* flat_normal = nullptr;
    const rhi::Texture* default_orm = nullptr;
    const rhi::Texture* black_emissive = nullptr;
};

// Cooks one mesh into a cluster table for the drawn item. Null when Strata is off.
using StrataFactory = std::function<renderer::strata::StrataCuller*(
    const std::vector<renderer::MeshVertex>&, const std::vector<u32>&,
    const std::vector<renderer::Submesh>&)>;

// The same factory with the importer's skinned hint. A rigid one-bone mesh carries all-zero joints, so
// the attribute stream alone cannot say the cooked product still needs a joint stream.
using StrataHintFactory = std::function<renderer::strata::StrataCuller*(
    const std::vector<renderer::MeshVertex>&, const std::vector<u32>&,
    const std::vector<renderer::Submesh>&, bool skinned_hint)>;

struct ColoredBox {
    Vec3 position;
    Vec3 color;
};

// The coloured boxes around the metallic/roughness sweep: unambiguous hard shadows and contact edges, and the
// content the shadow-path captures are compared on.
void append_colored_boxes(SceneBuilder& builder, const MaterialContext& material_context,
                          const ContentTextures& textures, renderer::Mesh& mesh,
                          const std::vector<renderer::MeshVertex>& vertices,
                          const std::vector<u32>& indices,
                          const std::vector<renderer::Submesh>& submeshes,
                          const std::vector<ColoredBox>& boxes, std::vector<DrawItem>& items,
                          const StrataFactory& strata);

} // namespace whale::pbr_sample
