#pragma once

#include "whale/asset/StrataFormat.h"
#include "whale/renderer/Mesh.h"
#include "whale/rhi/Device.h"
#include "strata/StrataSwPass.h"
#include "PbrTextures.h"

#include <vector>

namespace whale::pbr_sample {

struct StrataSwAbTextureSet {
    whale::rhi::Texture* albedo = nullptr;
    whale::rhi::Texture* normal = nullptr;
    whale::rhi::Texture* orm = nullptr;
    whale::rhi::Texture* alpha = nullptr;
    std::vector<whale::renderer::strata::StrataSwTexture> cpu;
};

// The deterministic A/B fixture the software raster draws: one mesh, optionally skinned, cooked into the same
// cluster pages the virtual-geometry path uses. It exists so `--strata-sw` and `--strata-sw-gbuffer` describe
// exactly the triangles the mesh path can draw, which is what makes the four captures comparable.
//
// `ready` is false when the cook fails or when the skinned fixture is requested (the cooked page format has no
// joint/weight channel, so that path builds its triangles straight from the vertex stream instead).
struct StrataSwAbFixture {
    std::vector<whale::renderer::MeshVertex> vertices;
    std::vector<whale::u32> indices;
    whale::asset::StrataAsset strata;
    std::vector<whale::u32> pages;
    bool ready = false;

    void build(bool needed, bool skin);
};

StrataSwAbTextureSet make_strata_sw_ab_textures(whale::rhi::Device& device,
                                                TextureStore& store);

} // namespace whale::pbr_sample
