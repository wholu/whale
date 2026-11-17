#pragma once

// The sample's shader-library family, out of `main.cpp`.
//
// One owner for every `ShaderLibrary` the sample loads, because the libraries are not movable and
// their lifetimes must all end before the device: keeping them in one object makes that order
// visible instead of relying on declaration order across a 300-line block. `load()` follows the same
// order the inline code used (base family, Strata pages, bindless, batch, UMBRA, skin cache), so a
// permutation that refuses to load leaves exactly the flag the inline code left false.
//
// Extracted verbatim from samples/pbr/main.cpp (module-layout split): the descriptor layout arrays,


#include "PbrDescriptorLayouts.h"
#include "PbrOptions.h"
#include "PbrSceneTypes.h"
#include "whale/renderer/ShaderLibrary.h"
#include "whale/rhi/Device.h"

#include <array>
#include <memory>
#include <vector>

namespace whale::pbr_sample {

// Everything the library family needs that belongs to the frame. Pointers rather than the objects:
// a layout the frame created somewhere else is only ever read here, and the caller keeps owning it.
struct PipelineInputs {
    // The base PBR library descriptor: vertex input, set layouts and the optional instanced module.
    // The frame keeps it because the pass pipelines below reuse it, so it must describe the same
    // vertex input the libraries were loaded with.
    const renderer::ShaderLibraryDesc& base_desc;
    const AssetPaths& paths;
    const DescriptorLayouts& layouts;
    const Options& options;
    const rhi::DescriptorSetLayout* ambient_volume_layout = nullptr;
    // Set 3 of the UMBRA receiver permutation; null when the paged atlas is off.
    const rhi::DescriptorSetLayout* umbra_receiver_layout = nullptr;
    // Set 7 of the page vertex stage; null when the geometry tier is off.
    const rhi::DescriptorSetLayout* strata_geometry_layout = nullptr;
    // Set 5 of the bindless permutation; null when the per-material path is active.
    const rhi::DescriptorSetLayout* bindless_layout = nullptr;
    // Set 4 of the skin-cache vertex stage; null unless --gpu-skin is live.
    const rhi::DescriptorSetLayout* skin_cache_layout = nullptr;
    bool bindless_active = false;
    bool umbra_active = false;
    bool strata_geometry_enabled = false;
};

class PipelineLibraries {
public:
    explicit PipelineLibraries(rhi::Device& device)
        : shaders(device), strata_page_shaders(device), strata_page_skinned_shaders(device),
          strata_page_prev_palette_shaders(device), strata_page_vtex_shaders(device),
          strata_page_skinned_vtex_shaders(device), bindless_shaders(device), bindless_umbra_shaders(device),
          vtex_shaders(device), vtex_umbra_shaders(device), bindless_vtex_shaders(device),
          bindless_vtex_umbra_shaders(device), scene_cull_shaders(device), umbra_shaders(device),
          skin_shaders(device), skin_umbra_shaders(device), device_(device) {}

    PipelineLibraries(const PipelineLibraries&) = delete;
    PipelineLibraries& operator=(const PipelineLibraries&) = delete;
    PipelineLibraries(PipelineLibraries&&) = delete;
    PipelineLibraries& operator=(PipelineLibraries&&) = delete;

    // Loads every module the options ask for. Returns false only for a module the sample cannot run
    // without (`main` then returns 1); an optional permutation that fails logs and leaves its
    // `*_ready` flag false, which is what routes those items back to the flat path.
    [[nodiscard]] bool load(const PipelineInputs& inputs);

    renderer::ShaderLibrary shaders;
    // Page-geometry vertex stage, per permutation. A missing skinned module cannot disable the
    // static page path, so each class has its own library.
    renderer::ShaderLibrary strata_page_shaders;
    renderer::ShaderLibrary strata_page_skinned_shaders;
    renderer::ShaderLibrary strata_page_prev_palette_shaders;
    renderer::ShaderLibrary strata_page_vtex_shaders;
    renderer::ShaderLibrary strata_page_skinned_vtex_shaders;
    // Bindless material array permutations (set 5; UMBRA replaces set 3, VTEX owns set 4).
    renderer::ShaderLibrary bindless_shaders;
    renderer::ShaderLibrary bindless_umbra_shaders;
    renderer::ShaderLibrary vtex_shaders;
    renderer::ShaderLibrary vtex_umbra_shaders;
    renderer::ShaderLibrary bindless_vtex_shaders;
    renderer::ShaderLibrary bindless_vtex_umbra_shaders;
    // `--scene-cull` batch family: instanced vertex module plus a per-item table at set 8.
    renderer::ShaderLibrary scene_cull_shaders;
    // UMBRA receiver permutations (set 3 replaced by the paged atlas).
    renderer::ShaderLibrary umbra_shaders;
    // GPU skin cache read path (set 4 is the cache instead of the material palette).
    renderer::ShaderLibrary skin_shaders;
    renderer::ShaderLibrary skin_umbra_shaders;

    bool strata_page_shaders_ready = false;
    bool strata_page_skinned_shaders_ready = false;
    bool strata_page_prev_palette_ready = false;
    bool strata_page_vtex_ready = false;
    bool strata_page_skinned_vtex_ready = false;
    // Two transparent page pipelines, indexed by double-sidedness (0 = one-sided, 1 = two-sided).
    // One-sided translucent pages cull back faces like every other page pipeline; two-sided pages
    // keep both faces: CM_None for two-sided bins, CM_CW otherwise).
    std::array<bool, 2> transparent_page_ready{};
    // The geometry tier is downgraded to false when the page vertex stage refuses to load.
    bool strata_geometry_enabled = false;
    std::array<std::unique_ptr<rhi::Pipeline>, 2> transparent_page_pipeline{};
    std::unique_ptr<rhi::DescriptorSetLayout> scene_cull_material_layout;
    std::vector<const rhi::DescriptorSetLayout*> scene_cull_set_layouts;

private:
    rhi::Device& device_;
};

} // namespace whale::pbr_sample
