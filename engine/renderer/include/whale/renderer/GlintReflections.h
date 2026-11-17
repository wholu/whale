#pragma once

#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/GlintSurfaces.h"
#include "whale/rhi/Device.h"

#include <filesystem>
#include <memory>

namespace whale::renderer {

// Glint L2 rough reflections: half-resolution GGX trace (screen-space first, surface-cache
// fallback), temporal + bilateral denoise, and a full-resolution specular composite.
//
// Diffuse GI is not touched. The composite only adds the reflected radiance with a Schlick
// Fresnel weight and a roughness fade; a pixel whose trace failed keeps its deferred lit value.
// The pass is opt-in behind `--glint-reflections`; without it no texture or pass is created.
struct GlintReflectionInputs {
    TextureHandle lit = FrameGraph::kInvalid;
    TextureHandle depth = FrameGraph::kInvalid;
    TextureHandle normals = FrameGraph::kInvalid;
    TextureHandle material = FrameGraph::kInvalid;
};

class GlintReflectionsPass {
public:
    GlintReflectionsPass();
    ~GlintReflectionsPass();
    GlintReflectionsPass(const GlintReflectionsPass&) = delete;
    GlintReflectionsPass& operator=(const GlintReflectionsPass&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& trace_shader,
                              const std::filesystem::path& denoise_shader,
                              const std::filesystem::path& composite_shader,
                              const std::filesystem::path& hzb_build_shader = {});
    void destroy();
    [[nodiscard]] bool valid() const;

    // Adds the reflection chain to `graph` and returns the new full-resolution HDR handle. When
    // only a debug view is requested, the trace/denoise passes are skipped and the composite
    // shader writes the requested visualization. Returns kInvalid when disabled.
    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph, const GlintReflectionInputs& inputs,
                                             const GlintSurfaceCachePass& cache,
                                             const GlintSurfaceConfig& config, u32 width, u32 height,
                                             const Vec3& camera_position, const Mat4& view,
                                             const Mat4& projection,
                                             const rhi::Buffer* probe_volume_block);
    [[nodiscard]] u64 memory_bytes() const;
    [[nodiscard]] const rhi::Texture* trace_texture() const { return trace_.get(); }
    [[nodiscard]] const rhi::Texture* output_texture() const { return output_.get(); }
    [[nodiscard]] bool enabled() const { return enabled_; }

private:
    struct FrameSlot {
        std::unique_ptr<rhi::Buffer> params;
        std::unique_ptr<rhi::DescriptorSet> trace;
        std::unique_ptr<rhi::DescriptorSet> denoise;
        std::unique_ptr<rhi::DescriptorSet> composite;
        std::unique_ptr<rhi::DescriptorSet> hzb;
    };

    [[nodiscard]] bool create_textures(u32 width, u32 height);
    [[nodiscard]] bool create_slots();
    void write_params(const GlintSurfaceConfig& config, u32 width, u32 height,
                      const Vec3& camera_position, const Mat4& view, const Mat4& projection,
                      u32 card_count, u32 box_count, bool bounce2_available);
    void record_trace(rhi::CommandList& commands);
    void record_denoise(rhi::CommandList& commands);
    void record_composite(rhi::CommandList& commands);
    void record_hzb_build(rhi::CommandList& commands);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> trace_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> composite_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> hzb_layout_;
    std::unique_ptr<rhi::Pipeline> hzb_pipeline_;
    std::unique_ptr<rhi::Buffer> hzb_;
    u32 hzb_levels_ = 0;
    std::unique_ptr<rhi::Pipeline> trace_pipeline_;
    std::unique_ptr<rhi::Pipeline> denoise_pipeline_;
    std::unique_ptr<rhi::Pipeline> composite_pipeline_;
    std::unique_ptr<rhi::Sampler> point_sampler_;
    std::unique_ptr<rhi::Sampler> linear_sampler_;

    std::unique_ptr<rhi::Texture> trace_;
    std::unique_ptr<rhi::Texture> denoised_;
    std::unique_ptr<rhi::Texture> output_;
    std::unique_ptr<rhi::Texture> scene_history_;
    std::unique_ptr<rhi::Texture> reflection_history_;
    std::unique_ptr<rhi::Texture> empty_texture_;
    std::unique_ptr<rhi::Buffer> empty_volume_;
    std::vector<FrameSlot> slots_;

    const rhi::Buffer* probe_volume_ = nullptr;
    Mat4 previous_view_projection_ = Mat4::identity();
    Mat4 view_ = Mat4::identity();
    Mat4 projection_ = Mat4::identity();
    u64 frame_index_ = 0;
    u32 width_ = 0;
    u32 height_ = 0;
    bool clear_history_ = true;
    bool enabled_ = false;
};

} // namespace whale::renderer
