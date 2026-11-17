#pragma once

#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Lightmap.h"
#include "whale/rhi/Device.h"

#include <array>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

namespace whale::renderer {

// Inputs for the fullscreen lightmap apply pass. `scene_color` is the lit HDR target, and
// `lightmap_uv` is the RGBA16Float prepass target written by lightmap_uv.frag:
//   xy = transformed atlas UV, z = (data index + 1) / 255, w = coverage.
// `albedo`, `normal` and `depth` are optional GBuffer reads; missing inputs fall back to white,
// +Y and "no background rejection" respectively.
struct LightmapApplyInputs {
    TextureHandle scene_color = FrameGraph::kInvalid;
    TextureHandle lightmap_uv = FrameGraph::kInvalid;
    TextureHandle atlas0 = FrameGraph::kInvalid;
    TextureHandle atlas1 = FrameGraph::kInvalid;
    TextureHandle albedo = FrameGraph::kInvalid;
    TextureHandle normal = FrameGraph::kInvalid;
    TextureHandle depth = FrameGraph::kInvalid;

    [[nodiscard]] bool valid() const {
        return scene_color != FrameGraph::kInvalid && lightmap_uv != FrameGraph::kInvalid &&
               atlas0 != FrameGraph::kInvalid && atlas1 != FrameGraph::kInvalid;
    }
};

struct LightmapApplySettings {
    bool enabled = true;
    LightmapQuality quality = LightmapQuality::High;
    // Multiplies the decoded irradiance. Zero disables the contribution without removing the
    // pass (useful for A/B captures).
    f32 intensity = 1.0f;
    // Per-lightmap records. The apply pass uploads this array to a storage buffer. An empty span
    // makes the pass copy the scene colour unchanged, so call sites never need a null check.
    std::span<const LightmapSceneData> scene_data;
};

// Fullscreen compute pass that decodes the baked atlases and adds the diffuse contribution to
// the lit image: radiance = albedo * irradiance / pi. The bake stores incident irradiance E, so
// the Lambertian BRDF supplies the 1/pi factor; the reference lightmap payload is already
// radiance and is multiplied by albedo directly.
//
// Descriptor sets (shader contract in lightmap_apply.comp):
//   set 0: 0 apply params UBO, 1 lightmap UV, 2 atlas 0, 3 atlas 1, 4 scene colour
//   set 1: 0 albedo, 1 world normal, 2 depth (1x1 fallbacks when absent)
//   set 2: 0 LightmapSceneData storage buffer (std430, 240-byte records)
//   set 3: 0 Rgba16Float storage image
class LightmapApplyPass {
public:
    static constexpr u32 kFramesInFlight = 3;
    static constexpr u32 kGroupSize = 8;

    struct Bindings {
        static constexpr u32 kParamsSet = 0;
        static constexpr u32 kGBufferSet = 1;
        static constexpr u32 kSceneDataSet = 2;
        static constexpr u32 kOutputSet = 3;
    };

    LightmapApplyPass();
    ~LightmapApplyPass();

    LightmapApplyPass(const LightmapApplyPass&) = delete;
    LightmapApplyPass& operator=(const LightmapApplyPass&) = delete;
    LightmapApplyPass(LightmapApplyPass&&) = delete;
    LightmapApplyPass& operator=(LightmapApplyPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& compute_shader);
    void destroy();
    [[nodiscard]] bool valid() const;

    // Allocates the composited HDR target and adds `lightmap.apply`. Returns kInvalid when the
    // pass is not created, disabled, or the required handles do not resolve.
    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph, const LightmapApplyInputs& inputs,
                                             const LightmapApplySettings& settings);

private:
    struct FrameSlot {
        std::unique_ptr<rhi::Buffer> params;
        std::unique_ptr<rhi::Buffer> scene_data;
        u64 scene_data_capacity = 0;
        std::unique_ptr<rhi::DescriptorSet> params_set;
        std::unique_ptr<rhi::DescriptorSet> gbuffer_set;
        std::unique_ptr<rhi::DescriptorSet> scene_data_set;
        std::unique_ptr<rhi::DescriptorSet> output_set;
    };

    void record(rhi::CommandList& commands, u64 frame_index, u32 width, u32 height);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> params_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> gbuffer_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> scene_data_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> output_layout_;
    std::unique_ptr<rhi::Sampler> linear_sampler_;
    std::unique_ptr<rhi::Sampler> point_sampler_;
    std::unique_ptr<rhi::Texture> white_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::array<FrameSlot, kFramesInFlight> slots_{};

    // Settings captured for the record callback.
    LightmapQuality quality_ = LightmapQuality::High;
    f32 intensity_ = 1.0f;
    f32 data_count_ = 0.0f;
    u32 flags_ = 0;
};

// Raster pipeline for the lightmap UV prepass. The caller begins rendering into an RGBA16Float
// target (optionally with the GBuffer depth attachment), binds camera set 0 and the per-draw
// material set 1, then issues the same draws as the opaque pass. lightmap_uv.frag reads
// MaterialUniforms::lightmap_uv_transform/lightmap_params and writes the contract above.
class LightmapUvPass {
public:
    LightmapUvPass();
    ~LightmapUvPass();

    LightmapUvPass(const LightmapUvPass&) = delete;
    LightmapUvPass& operator=(const LightmapUvPass&) = delete;
    LightmapUvPass(LightmapUvPass&&) = delete;
    LightmapUvPass& operator=(LightmapUvPass&&) = delete;

    // `attributes`/`vertex_stride` describe the mesh vertex layout shared with the opaque
    // pipeline. `depth_test` requires the target to carry a Depth32Float attachment.
    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& shader_directory,
                              const rhi::DescriptorSetLayout& camera_layout,
                              const rhi::DescriptorSetLayout& material_layout,
                              std::span<const rhi::VertexAttribute> attributes,
                              u32 vertex_stride, bool depth_test = true);
    void destroy();
    [[nodiscard]] bool valid() const;

    // Binds the prepass pipeline. Descriptor sets and the draw are the caller's responsibility.
    void bind(rhi::CommandList& commands) const;

private:
    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::Pipeline> pipeline_;
};

} // namespace whale::renderer
