#pragma once

#include "whale/renderer/FrameGraph.h"
#include "whale/rhi/Device.h"

#include <filesystem>
#include <memory>

namespace whale::renderer {

struct DepthOfFieldSettings {
    f32 focal_distance = 12.0f; // metres
    f32 focal_region = 3.0f;    // metres held in focus past the focal distance
    f32 near_transition = 2.0f; // metres
    f32 far_transition = 10.0f; // metres
    f32 aperture = 0.5f;        // the reference depth-of-field scale
    f32 focal_length_mm = 35.0f;
    f32 max_coc_pixels = 8.0f;
    f32 near_plane = 0.1f;
    f32 far_plane = 200.0f;
};

// Half-resolution gather depth of field.
//
// dof.coc downsamples colour and stores the signed CoC in alpha; dof.gather takes nine taps on
// a golden-angle disk and weights them by the sample CoC so sharp foreground never bleeds into
// a blurred background; dof.composite upsamples at full resolution and blends on CoC. The
// 9-tap count and the half-resolution layout are the R9 gate (renderer2-spec section 3); the
// CoC equation matches the CPU oracle in PostReference.h.
class DepthOfFieldPass {
public:
    DepthOfFieldPass();
    ~DepthOfFieldPass();

    DepthOfFieldPass(const DepthOfFieldPass&) = delete;
    DepthOfFieldPass& operator=(const DepthOfFieldPass&) = delete;
    DepthOfFieldPass(DepthOfFieldPass&&) = delete;
    DepthOfFieldPass& operator=(DepthOfFieldPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                              const std::filesystem::path& coc_shader,
                              const std::filesystem::path& gather_shader,
                              const std::filesystem::path& composite_shader);

 // Adds dof.coc, dof.gather and dof.composite. Returns the full-resolution result.
    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph, TextureHandle source,
                                             TextureHandle depth,
                                             const DepthOfFieldSettings& settings);

    [[nodiscard]] bool valid() const;

 // Releases every device object. Call before the device is destroyed.
    void destroy();

    static constexpr u32 kGatherTaps = 9;

private:
    struct CocParams {
        f32 focal_distance = 8.0f;
        f32 focal_region = 1.5f;
        f32 near_transition = 2.0f;
        f32 far_transition = 6.0f;
        f32 aperture = 0.5f;
        f32 max_coc_pixels = 8.0f;
        f32 near_plane = 0.1f;
        f32 far_plane = 200.0f;
    };
    static_assert(sizeof(CocParams) == 32);

    struct GatherParams {
        f32 half_width = 1.0f;
        f32 half_height = 1.0f;
        f32 max_coc_half_pixels = 4.0f;
        f32 pad = 0.0f;
    };
    static_assert(sizeof(GatherParams) == 16);

    struct CompositeParams {
        f32 width = 1.0f;
        f32 height = 1.0f;
        f32 max_coc_pixels = 8.0f;
        f32 pad = 0.0f;
    };
    static_assert(sizeof(CompositeParams) == 16);

    struct BoundPass {
        std::shared_ptr<rhi::Buffer> params;
        std::shared_ptr<rhi::DescriptorSet> set;
    };

    [[nodiscard]] BoundPass bind_coc(const rhi::Texture& source, const rhi::Texture& depth,
                                     const CocParams& params);
    [[nodiscard]] BoundPass bind_gather(const rhi::Texture& color_coc, const GatherParams& params);
    [[nodiscard]] BoundPass bind_composite(const rhi::Texture& source, const rhi::Texture& gathered,
                                           const rhi::Texture& color_coc,
                                           const CompositeParams& params);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> coc_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> gather_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> composite_layout_;
    std::unique_ptr<rhi::Sampler> linear_sampler_;
    std::unique_ptr<rhi::Sampler> point_sampler_;
    std::unique_ptr<rhi::Pipeline> coc_pipeline_;
    std::unique_ptr<rhi::Pipeline> gather_pipeline_;
    std::unique_ptr<rhi::Pipeline> composite_pipeline_;
};

} // namespace whale::renderer
