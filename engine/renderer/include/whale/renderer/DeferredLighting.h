#pragma once

#include "whale/renderer/CloudShadowFallback.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/GBuffer.h"
#include "whale/renderer/LayeredMaterial.h"
#include "whale/rhi/Device.h"

#include <array>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

namespace whale::renderer {

struct DecalTargets;

// Per-frame inputs the deferred lighting compute needs. The camera/lights/view/shadow entries are
// frame-slot ring buffers owned by the caller; the textures are persistent.
struct DeferredLightingResources {
    std::span<const rhi::Buffer* const> camera;
    std::span<const rhi::Buffer* const> lights;
    std::span<const rhi::Buffer* const> view;
    std::span<const rhi::Buffer* const> shadow;
    const rhi::Texture* irradiance = nullptr;
    const rhi::Texture* prefiltered = nullptr;
    const rhi::Texture* brdf_lut = nullptr;
    const rhi::Texture* shadow_map = nullptr;
 // Optional volumetric cloud shadow map and its per-frame 208-byte receiver block. When the
 // map is null or the span is empty the pass binds its white/zero fallback, so set 3 stays
 // complete and the shader takes its strength-0 early-out.
    const rhi::Texture* cloud_shadow_map = nullptr;
    std::span<const rhi::Buffer* const> cloud_shadow;
 // Optional paged-shadow atlas. When set, set 3 carries the UMBRA UBOs and array instead of
 // the cascade set, and the pass must have been created with `umbra = true`.
    std::span<const rhi::Buffer* const> umbra_params;
    std::span<const rhi::Buffer* const> umbra_page_tables;
    const rhi::Texture* umbra_atlas = nullptr;
 // Optional Glint L1 probe field. When null the pass binds empty defaults and samples IBL.
 // The handles are the graph imports of the same textures (used for dependency edges).
    const rhi::Texture* probe_irradiance = nullptr;
    const rhi::Texture* probe_depth = nullptr;
    const rhi::Buffer* probe_volume = nullptr;
    const rhi::Buffer* probe_state = nullptr;
 // Optional Glint L2 diffuse injection (`--glint-diffuse`). The four storage buffers are the
 // live card cache; when any is null (or the weight is zero) the pass binds zeroed defaults and
 // the shader takes its sky-only path. `glint_surface_card_count` bounds the card search.
    bool glint_diffuse = false;
    f32 glint_diffuse_weight = 1.0f;
    bool glint_surface_denoise = false;
    u32 glint_surface_card_count = 0;
    const rhi::Buffer* glint_surface_cards = nullptr;
    const rhi::Buffer* glint_surface_pages = nullptr;
    const rhi::Buffer* glint_surface_texels = nullptr;
    const rhi::Buffer* glint_surface_indirect = nullptr;
 // Optional second-generation indirect atlas (`--glint-bounce2`) plus its gain. Null or a zero
 // gain keeps the injection on the first generation, which is byte-identical to the pre-bounce2
 // build. This is the only path that puts the surface-cache radiosity into the shaded image, so
 // without it the second bounce stayed invisible outside the debug views.
    const rhi::Buffer* glint_surface_bounce2 = nullptr;
    f32 glint_bounce2_gain = 0.0f;
 // Optional layered-material record buffer (LayeredMaterialLibrary::data()). When null the
 // pass binds one empty record and the shader keeps the single-layer PBR path.
    const rhi::Buffer* layered_materials = nullptr;
 // Optional AmbientVolume field blocks (header + records) and culling-grid storage buffers.
 // When null the pass binds an enabled=0 header and a one-entry grid, so the identity sample
 // leaves the sky/Glint ambient untouched.
    const rhi::Buffer* ambient_volume_params = nullptr;
    const rhi::Buffer* ambient_volume_grid = nullptr;
 // Optional per-frame-slot probe volume blocks. When empty, `probe_volume` is used for all.
    std::span<const rhi::Buffer* const> probe_volumes;
    TextureHandle probe_irradiance_handle = FrameGraph::kInvalid;
    TextureHandle probe_depth_handle = FrameGraph::kInvalid;

    [[nodiscard]] bool valid() const {
        const bool shadows = shadow_map != nullptr || umbra_atlas != nullptr;
        const bool umbra_complete =
            umbra_atlas == nullptr ||
            (umbra_params.size() == camera.size() && umbra_page_tables.size() == camera.size());
        return !camera.empty() && camera.size() == lights.size() && camera.size() == view.size() &&
               camera.size() == shadow.size() && irradiance != nullptr && prefiltered != nullptr &&
               brdf_lut != nullptr && shadows && umbra_complete;
    }
};

// Fullscreen deferred directional + point lighting. One compute pass reads the GBuffer and depth,
// reconstructs world position with the inverse view-projection, evaluates the cascaded sun, the
// two point lights, IBL ambient and the procedural sky for background pixels, then writes
// Rgba16Float through a storage image.
//
// Descriptor set layout (bindings are part of the shader contract in deferred_light.comp):
// set 0: 0 camera UBO, 1 lights UBO, 2 view UBO
// set 1: 0 albedo, 1 normal, 2 material, 3 depth
// set 2: 0 irradiance cube, 1 prefiltered cube, 2 BRDF LUT
// set 3: 0 shadow UBO, 1 comparison cascade array, 2 raw cascade array
// (UMBRA permutation: 0 UMBRA params UBO, 1 page-table UBO, 2 comparison page atlas,
// 3 raw page atlas)
// set 4: 0 Rgba16Float storage image
// set 5: 0 decal albedo, 1 decal normal, 2 decal material (R4 DBuffer; 1x1 empty defaults)
// set 6: 0 probe irradiance atlas, 1 probe depth atlas, 2 probe volume UBO, 3 probe state buffer
// (Glint L1); 4 card table, 5 page table, 6 surface texels, 7 indirect atlas,
// 8 GlintGpuDiffuseParams (Glint L2 diffuse; empty defaults when off)
// set 7: 0 layered-material std430 record buffer (S1; one empty record when unused)
class DeferredLightingPass {
public:
    static constexpr u32 kPassCount = 1;
    static constexpr u32 kDescriptorSetCount = 9;

    DeferredLightingPass();
    ~DeferredLightingPass();

    DeferredLightingPass(const DeferredLightingPass&) = delete;
    DeferredLightingPass& operator=(const DeferredLightingPass&) = delete;
    DeferredLightingPass(DeferredLightingPass&&) = delete;
    DeferredLightingPass& operator=(DeferredLightingPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& compute_shader,
                              bool umbra = false);
    void destroy();
    [[nodiscard]] bool valid() const;

 // Allocates the lit output and adds `deferred.lighting`. `shadow` is optional (kInvalid when
 // shadows are off). `decals` is optional; when null the pass binds empty 1x1 DBuffer defaults
 // and the shader takes its coverage-0 path. Returns the lit color handle, or kInvalid.
    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph, const GBufferTargets& gbuffer,
                                             TextureHandle shadow,
                                             const DeferredLightingResources& resources,
                                             const DecalTargets* decals = nullptr);

    struct Bindings {
        static constexpr u32 kFrameSet = 0;
        static constexpr u32 kGBufferSet = 1;
        static constexpr u32 kIblSet = 2;
        static constexpr u32 kShadowSet = 3;
        static constexpr u32 kOutputSet = 4;
        static constexpr u32 kDecalSet = 5;
        static constexpr u32 kProbeSet = 6;
        static constexpr u32 kLayeredSet = 7;
        static constexpr u32 kAmbientSet = 8;
    };

private:
    struct FrameSlot {
        std::unique_ptr<rhi::DescriptorSet> frame;
        std::unique_ptr<rhi::DescriptorSet> gbuffer;
        std::unique_ptr<rhi::DescriptorSet> ibl;
        std::unique_ptr<rhi::DescriptorSet> shadow;
        std::unique_ptr<rhi::DescriptorSet> output;
        std::unique_ptr<rhi::DescriptorSet> decals;
        std::unique_ptr<rhi::DescriptorSet> probes;
        std::unique_ptr<rhi::DescriptorSet> layered;
        std::unique_ptr<rhi::DescriptorSet> ambient;
 // Per-slot L2 diffuse parameter block. Written every frame from the resources so the
 // weight and card count never lag a frame behind the surface cache.
        std::unique_ptr<rhi::Buffer> glint_diffuse_params;
    };

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> frame_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> gbuffer_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> ibl_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> shadow_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> umbra_shadow_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> output_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> decal_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> probe_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> layered_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> ambient_layout_;
    std::unique_ptr<rhi::Sampler> point_sampler_;
    std::unique_ptr<rhi::Sampler> ibl_sampler_;
    std::unique_ptr<rhi::Sampler> shadow_compare_sampler_;
    std::unique_ptr<rhi::Sampler> shadow_raw_sampler_;
 // White 1x1 map + zeroed 208-byte block for set 3 bindings 4/5 when no cloud shadow pass
 // is supplied. Its sampler is linear/clamp, matching the reference's CloudShadowmapSampler.
    CloudShadowFallback cloud_shadow_fallback_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    bool umbra_ = false;
 // Empty DBuffer stand-ins keep the descriptor set valid when no decal pass runs. Coverage 0.
    std::unique_ptr<rhi::Texture> empty_decal_albedo_;
    std::unique_ptr<rhi::Texture> empty_decal_normal_;
    std::unique_ptr<rhi::Texture> empty_decal_material_;
 // 1x1 Rgba16Float probe defaults and an enabled=0 volume block keep set 6 always valid.
    std::unique_ptr<rhi::Texture> empty_probe_irradiance_;
    std::unique_ptr<rhi::Texture> empty_probe_depth_;
    std::unique_ptr<rhi::Buffer> empty_probe_volume_;
    std::unique_ptr<rhi::Buffer> empty_probe_state_;
 // One zeroed storage buffer per L2 input keeps set 6 bindings 4..7 valid when the surface
 // cache is off; the zeroed diffuse param block disables the card search.
    std::unique_ptr<rhi::Buffer> empty_glint_cards_;
    std::unique_ptr<rhi::Buffer> empty_glint_pages_;
    std::unique_ptr<rhi::Buffer> empty_glint_surface_;
    std::unique_ptr<rhi::Buffer> empty_glint_indirect_;
    std::unique_ptr<rhi::Buffer> empty_glint_bounce2_;
    std::unique_ptr<rhi::Buffer> empty_glint_diffuse_params_;
 // One zeroed layered-material record keeps set 7 valid when the frame has no layered material.
    std::unique_ptr<rhi::Buffer> empty_layered_materials_;
 // Enabled=0 header + one-entry grid keep set 8 valid when AmbientVolumes are off.
    std::unique_ptr<rhi::Buffer> empty_ambient_params_;
    std::unique_ptr<rhi::Buffer> empty_ambient_grid_;
    std::vector<FrameSlot> slots_;
};

} // namespace whale::renderer
