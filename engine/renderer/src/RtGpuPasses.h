#pragma once

// Acquisition structures and per-pass GPU objects for the ray-traced effects (lane A).
//
// The pipeline is split by concern so no single file owns the whole feature:
//
//   RtGpuParams.h       std140 parameter blocks shared with the shaders
//   RtGpuShadows.cpp    the shadow-visibility compute pass
//   RtGpuReflections.cpp the reflection-trace compute pass
//   RtGpuComposite.cpp  the full-screen composite that blends both onto the lit image
//   RtGpuPasses.cpp     the facade that owns the passes and wires them into a FrameGraph
//
// Each pass owns nothing the caller has to know about beyond its record() entry point. A pass
// reports valid() == false when its shader is missing or the device cannot create the pipeline, and
// RayTracedEffects::add_to_graph() then leaves the raster fallback in place.

#include "whale/renderer/RtGpuParams.h"
#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/RayTracing.h"

#include <array>
#include <filesystem>
#include <memory>
#include <vector>

namespace whale::renderer {

[[nodiscard]] std::vector<u8> read_rt_binary(const std::filesystem::path& path);

// ---------------------------------------------------------------------------------------------
// Shadow visibility pass
// ---------------------------------------------------------------------------------------------

// Owns the shadow-visibility compute pipeline, one descriptor set per frame in flight, and the
// per-frame parameter upload. The pass is the GPU twin of rt_shadow_visibility().
class RtShadowPass {
public:
    static constexpr u32 kRing = 3;

    RtShadowPass();
    ~RtShadowPass();

    RtShadowPass(const RtShadowPass&) = delete;
    RtShadowPass& operator=(const RtShadowPass&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& shader,
                              const std::filesystem::path& depth_input,
                              const std::filesystem::path& normal_input);
    void destroy();
    [[nodiscard]] bool valid() const;
    [[nodiscard]] rhi::DescriptorSetLayout* layout() const { return layout_.get(); }

    // Binds the per-frame accelerator, parameter buffer and GBuffer inputs. `visibility` is the
    // output storage image. Returns false when the pass is not ready or an argument is null.
    bool bind_frames(rhi::Device& device, const rhi::AccelerationStructure& tlas,
                     const rhi::Texture& depth, const rhi::Texture* normals,
                     const rhi::Texture& visibility);
    // Fills the parameter block for one frame and uploads it into that slot.
    void update_params(u64 frame_index, const RtGpuShadowParams& params);
    // Dispatch. `width`/`height` are the full-resolution dims; the shader clamps internally.
    void record(rhi::CommandList& commands, u64 frame_index);

private:
    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::unique_ptr<rhi::Sampler> sampler_;
    std::array<std::unique_ptr<rhi::Buffer>, kRing> params_{};
    std::array<std::unique_ptr<rhi::DescriptorSet>, kRing> sets_{};
    std::array<bool, kRing> bound_{};
    u32 width_ = 0;
    u32 height_ = 0;
};

// ---------------------------------------------------------------------------------------------
// Reflection trace pass
// ---------------------------------------------------------------------------------------------

// Owns the reflection-trace compute pipeline. Output: world-space hit position in rgb and a
// confidence in a; the composite resolves the shaded colour from the scene texture.
class RtReflectionPass {
public:
    static constexpr u32 kRing = 3;

    RtReflectionPass();
    ~RtReflectionPass();

    RtReflectionPass(const RtReflectionPass&) = delete;
    RtReflectionPass& operator=(const RtReflectionPass&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& shader,
                              const std::filesystem::path& depth_input,
                              const std::filesystem::path& normal_input,
                              const std::filesystem::path& material_input,
                              const std::filesystem::path& scene_input);
    void destroy();
    [[nodiscard]] bool valid() const;
    [[nodiscard]] rhi::DescriptorSetLayout* layout() const { return layout_.get(); }

    bool bind_frames(rhi::Device& device, const rhi::AccelerationStructure& tlas,
                     const rhi::Texture& depth, const rhi::Texture* normals,
                     const rhi::Texture* material, const rhi::Texture& scene,
                     const rhi::Texture& out_reflection);
    void update_params(u64 frame_index, const RtGpuReflectionParams& params);
    void record(rhi::CommandList& commands, u64 frame_index);

private:
    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::unique_ptr<rhi::Sampler> sampler_;
    std::array<std::unique_ptr<rhi::Buffer>, kRing> params_{};
    std::array<std::unique_ptr<rhi::DescriptorSet>, kRing> sets_{};
    std::array<bool, kRing> bound_{};
    u32 width_ = 0;
    u32 height_ = 0;
};

// ---------------------------------------------------------------------------------------------
// Composite pass
// ---------------------------------------------------------------------------------------------

// Full-screen fragment composite. Multiplies the lit image by shadow visibility and adds the
// reflection term by confidence. Writes the graph's backbuffer handle.
class RtCompositePass {
public:
    static constexpr u32 kRing = 3;

    RtCompositePass();
    ~RtCompositePass();

    RtCompositePass(const RtCompositePass&) = delete;
    RtCompositePass& operator=(const RtCompositePass&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& fragment_shader,
                              const std::filesystem::path& fullscreen_vertex_shader);
    void destroy();
    [[nodiscard]] bool valid() const;
    [[nodiscard]] rhi::DescriptorSetLayout* layout() const { return layout_.get(); }

    bool bind_frames(rhi::Device& device, const rhi::Texture& scene, const rhi::Texture& shadow,
                     const rhi::Texture& reflection);
    void update_params(u64 frame_index, const RtGpuCompositeParams& params);
    void record(rhi::CommandList& commands, u64 frame_index);

private:
    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::unique_ptr<rhi::Sampler> sampler_;
    std::array<std::unique_ptr<rhi::Buffer>, kRing> params_{};
    std::array<std::unique_ptr<rhi::DescriptorSet>, kRing> sets_{};
    std::array<bool, kRing> bound_{};
};

} // namespace whale::renderer
