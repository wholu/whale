#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/renderer/CloudSkyAO.h"
#include "whale/rhi/Device.h"

#include <filesystem>
#include <memory>
#include <string>

namespace whale::renderer {

// std140 layout shared with shaders/glsl/cloud_sky_ao_filter.comp (48 bytes).
struct CloudSkyAOFilterUniforms {
    Vec4 size_inv_size;             // x/y resolution, z/w 1/resolution
    Vec4 texel_world_size_inv_size; // x/y texel world size m, z/w its inverse
    Vec4 params;                    // x layer start height m, y aperture mul, z aperture add
};
static_assert(sizeof(CloudSkyAOFilterUniforms) == 48,
              "CloudSkyAOFilterUniforms must match std140");

// GPU hemisphere filter of the SkyAO trace map.
//
// Mirrors the `PERMUTATION_SKYAO` branch of the reference's MainShadowFilterCS
// (VolumetricCloud.usf:2015-2065) and its dispatch setup
// (VolumetricCloudRendering.cpp:1951-1980). Unlike CloudShadowFilterPass this pass is neither a
// halving 2x2 gather nor temporally reprojected: it keeps the trace resolution and runs one
// 64-sample hemisphere integration per texel.
//
// The pass is created only when the opt-in SkyAO lane is on. Its output is a pass-owned
// RGBA16F storage image the sky consumer binds through SkyAtmospherePass.
class CloudSkyAOFilterPass {
public:
    CloudSkyAOFilterPass();
    ~CloudSkyAOFilterPass();

    CloudSkyAOFilterPass(const CloudSkyAOFilterPass&) = delete;
    CloudSkyAOFilterPass& operator=(const CloudSkyAOFilterPass&) = delete;
    CloudSkyAOFilterPass(CloudSkyAOFilterPass&&) = delete;
    CloudSkyAOFilterPass& operator=(CloudSkyAOFilterPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device,
                              const std::filesystem::path& shader_directory,
                              const CloudSkyAOFilterConstants& constants,
                              std::string* error = nullptr);

 // Reallocates the output when the trace resolution changes. Safe to call every graph rebuild.
    [[nodiscard]] bool resize(rhi::Device& device, u32 resolution,
                              std::string* error = nullptr);

    [[nodiscard]] bool valid() const { return pipeline_ != nullptr && output_ != nullptr; }
    [[nodiscard]] u32 resolution() const { return resolution_; }
    [[nodiscard]] rhi::Texture* output() const { return output_.get(); }

 // Binds the trace map to the filter's source sampler. Call once after create/resize, before
 // the first record; the descriptor is not rewritten per frame.
    void set_source(rhi::Device& device, rhi::Texture* trace_map);

 // Releases every device object. Call before the device is destroyed.
    void destroy();

    void record(rhi::CommandList& commands);

private:
    [[nodiscard]] bool create_output(rhi::Device& device, u32 resolution,
                                     std::string* error);
    void write_uniforms();

    u32 resolution_ = 0;
    CloudSkyAOFilterConstants constants_{};
    rhi::Texture* source_ = nullptr;

    std::unique_ptr<rhi::Texture> output_;
 // Keeps binding 1 valid before set_source(). The trace map is bound before the first record.
    std::unique_ptr<rhi::Texture> fallback_;
    std::unique_ptr<rhi::Sampler> sampler_;
    std::unique_ptr<rhi::Buffer> uniforms_;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::DescriptorSet> set_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
};

} // namespace whale::renderer
