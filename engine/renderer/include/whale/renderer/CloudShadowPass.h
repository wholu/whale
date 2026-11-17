#pragma once

#include "whale/core/Config.h"
#include "whale/renderer/CloudNoiseVolume.h"
#include "whale/renderer/CloudShadow.h"
#include "whale/rhi/Device.h"

#include <array>
#include <filesystem>
#include <memory>
#include <string>

namespace whale::renderer {

// Per-frame inputs for the light-space cloud shadow trace.
struct CloudShadowPassParams {
    CloudShadowFrame frame{};
    CloudLayerParams layer{};
 // Must match the view trace's params or the shadow would be cast by a different noise field.
    CloudNoiseParams noise{};
    f32 time = 0.0f;
};

// Compute pass that renders volumetric cloud shadow map.
//
// The trace follows SHADER_SHADOW_PS (VolumetricCloud.usf:1787-1955); the frame and defaults
// follow VolumetricCloudRendering.cpp:1668-1827/375-434. The map stores front depth (km), mean
// extinction (1/m) and maximum optical depth, all strength-scaled. the reference then runs an optional
// spatial/temporal filter (SHADER_SHADOW_FILTER_CS); that chain is intentionally not part of
// this pass and is documented in docs/cloud-shadows.md.
//
// The pass is opt-in with the cloud feature. When it is disabled the receiver binds
// CloudShadowFallback (white map + zeroed block) instead, so the default frame is unchanged.
class CloudShadowPass {
public:
 // Maximum RHI frames in flight; the sample passes frame_index() % kFramesInFlight.
    static constexpr u32 kFramesInFlight = 3;

    CloudShadowPass();
    ~CloudShadowPass();

    CloudShadowPass(const CloudShadowPass&) = delete;
    CloudShadowPass& operator=(const CloudShadowPass&) = delete;
    CloudShadowPass(CloudShadowPass&&) = delete;
    CloudShadowPass& operator=(CloudShadowPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& shader_directory,
                              u32 resolution, std::string* error = nullptr);

 // Reallocates the map when the requested resolution changes. Safe to call every graph
 // rebuild; returns true immediately when the resolution is unchanged.
    [[nodiscard]] bool resize(rhi::Device& device, u32 resolution,
                              std::string* error = nullptr);

    [[nodiscard]] bool valid() const { return pipeline_ != nullptr && shadow_map_ != nullptr; }
    [[nodiscard]] rhi::Texture* shadow_map() const { return shadow_map_.get(); }
    [[nodiscard]] rhi::Buffer* uniform_buffer(u32 frame) {
        return uniforms_[frame % kFramesInFlight].get();
    }
    [[nodiscard]] u32 resolution() const { return resolution_; }

 // Releases every device object. Call before the device is destroyed.
    void destroy();

 // Binds the baked cloud noise volume to binding 2 of every frame slot. Until this is called
 // the pass keeps its own 1x1 white fallback, so mode 0 never samples an unbound descriptor.
    void set_noise_texture(rhi::Device& device, rhi::Texture& texture, rhi::Sampler& sampler);

 // Writes the per-frame uniform block. frame is the caller's frame slot modulo
 // kFramesInFlight. An invalid frame writes a zeroed block (strength 0), which keeps the
 // receiver on its lit early-out.
    void update(rhi::Device& device, u32 frame, const CloudShadowPassParams& params);

    void record(rhi::CommandList& commands, u32 frame);

private:
    [[nodiscard]] bool create_target(rhi::Device& device, u32 resolution, std::string* error);
    void rebind_target();

    u32 resolution_ = 0;
    u32 frames_in_flight_ = 0;

    std::unique_ptr<rhi::Texture> shadow_map_;
 // Keeps binding 2 valid when the caller never supplies a baked volume.
    std::unique_ptr<rhi::Texture> noise_fallback_;
    std::unique_ptr<rhi::Sampler> noise_fallback_sampler_;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::array<std::unique_ptr<rhi::Buffer>, kFramesInFlight> uniforms_;
    std::array<std::unique_ptr<rhi::DescriptorSet>, kFramesInFlight> sets_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
};

} // namespace whale::renderer
