// Deferred GBuffer pipelines and the deferred lighting pass.
//
// The deferred branch draws opaque PBR materials into a four-target GBuffer and lights it with
// one fullscreen compute pass. Every permutation below writes the same channels, so they all
// run from one pipeline description; only the vertex source, the fragment source and the
// descriptor-set layout differ.
//
// The object owns rhi::Pipeline handles, which are not movable and must be destroyed before the
// device, so one owner keeps the lifetime explicit instead of relying on the order of four
// hundred lines of declarations.
#pragma once

#include "PbrOptions.h"
#include "PbrSceneTypes.h"
#include "whale/renderer/DeferredLighting.h"
#include "whale/rhi/Resources.h"
#include "whale/rhi/Device.h"
#include "whale/rhi/Resources.h"

#include <array>
#include <memory>
#include <span>
#include <vector>

namespace whale::pbr_sample {

struct DescriptorLayouts;

// Everything the GBuffer needs from the frame. Nothing here outlives setup: the descriptor
// layouts are owned by `DescriptorLayouts`, the attribute tables and the two optional layout
// pointers point into the caller's frame.
struct GBufferCreateInputs {
    rhi::Device& device;
    const AssetPaths& paths;
    const Options& options;
    const DescriptorLayouts& layouts;

    // The shared bindless texture array (set 3 of the bindless GBuffer variants).
    const rhi::DescriptorSetLayout* bindless_texture_layout = nullptr;
    // Stand-in layout for the sets a bindless permutation does not read.
    const rhi::DescriptorSetLayout* bindless_empty_layout = nullptr;
    // Per-item material table at set 8 (`--scene-cull` deferred batch only).
    const rhi::DescriptorSetLayout* scene_cull_material_layout = nullptr;
    // Skin-cache storage buffer (set 2 of the GPU-skin cache-read permutation only).
    const rhi::DescriptorSetLayout* skin_cache_layout = nullptr;
    // Strata geometry page pool (set 7 of every page permutation).
    const rhi::DescriptorSetLayout* strata_geometry_layout = nullptr;

    std::span<const rhi::VertexAttribute> attributes;
    std::span<const rhi::VertexAttribute> static_attributes;
    std::span<const rhi::VertexAttribute> instance_attributes;

    bool deferred_enabled = false;
    bool bindless_active = false;
    bool umbra_active = false;
    bool gpu_skin_active = false;
    // Strata page vertex modules that the caller managed to load.
    bool strata_page_ready = false;
    bool strata_page_skinned_ready = false;
    bool strata_page_prev_palette_ready = false;
};

class GBufferPipelines {
public:
    GBufferPipelines();

    GBufferPipelines(const GBufferPipelines&) = delete;
    GBufferPipelines& operator=(const GBufferPipelines&) = delete;
    GBufferPipelines(GBufferPipelines&&) = delete;
    GBufferPipelines& operator=(GBufferPipelines&&) = delete;

    // Returns false only for a permutation the frame cannot run without. The optional
    // permutations log a warning and clear their `*_ready` flag instead, so the caller keeps a
    // working path (the flat GBuffer draw).
    [[nodiscard]] bool create(const GBufferCreateInputs& inputs);

    // [skinned][double_sided]
    std::array<std::unique_ptr<rhi::Pipeline>, 4> opaque;
    std::array<std::unique_ptr<rhi::Pipeline>, 4> vtex;
    std::array<std::unique_ptr<rhi::Pipeline>, 4> bindless;
    std::array<std::unique_ptr<rhi::Pipeline>, 4> bindless_vtex;
    // [double_sided]; the vertex stage is the batch module and the fragment stage reads the
    // per-item material row from flat varyings.
    std::array<std::unique_ptr<rhi::Pipeline>, 2> batch;
    bool batch_ready = false;
    // [double_sided] cache-read pipelines for the GPU skin path.
    std::array<std::unique_ptr<rhi::Pipeline>, 2> skin_cache;
    // ALPHA_MASK permutation, static and skinned.
    std::array<std::unique_ptr<rhi::Pipeline>, 2> alpha;
    std::array<std::unique_ptr<rhi::Pipeline>, 2> alpha_skinned;

    // Strata page geometry, vertex input removed and the culler's set 7 appended.
    std::array<std::unique_ptr<rhi::Pipeline>, 2> page;
    std::array<std::unique_ptr<rhi::Pipeline>, 2> page_skinned;
    std::array<std::unique_ptr<rhi::Pipeline>, 2> page_prev_palette;
    std::array<std::unique_ptr<rhi::Pipeline>, 2> page_alpha;
    std::array<std::unique_ptr<rhi::Pipeline>, 2> page_skinned_alpha;
    std::array<std::unique_ptr<rhi::Pipeline>, 2> page_vtex;
    std::array<std::unique_ptr<rhi::Pipeline>, 2> page_skinned_vtex;
    std::array<std::unique_ptr<rhi::Pipeline>, 2> page_bindless;
    bool page_ready = false;
    bool page_skinned_ready = false;
    bool page_prev_palette_ready = false;
    bool page_alpha_ready = false;
    bool page_skinned_alpha_ready = false;
    bool page_vtex_ready = false;
    bool page_skinned_vtex_ready = false;
    bool page_bindless_ready = false;

    renderer::DeferredLightingPass lighting;
};

} // namespace whale::pbr_sample
