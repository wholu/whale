#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/renderer/AtmosphereMultiScatter.h"
#include "whale/rhi/Device.h"

#include <filesystem>
#include <memory>
#include <string>

namespace whale::renderer {

// std140 block shared with shaders/glsl/atmosphere_multiscatter.comp (32 bytes) and with the
// consumer declared in the same place.
struct MultiScatterUniforms {
    Vec4 params; // x lut sample count, y high quality, z multi scattering factor, w unused
    Vec4 albedo; // rgb ground albedo, w unused
};
static_assert(sizeof(MultiScatterUniforms) == 32, "MultiScatterUniforms must match std140");

// GPU pass that bakes the reference's multiple-scattering LUT.
//
// The pass owns the LUT texture, its uniform block and the compute pipeline that fills it. It is
// deliberately small: the CPU mirror in AtmosphereMultiScatter.cpp holds the maths, this unit
// only owns device objects and the dispatch, and `SkyAtmospherePass` only samples the result.
class AtmosphereMultiScatterPass {
public:
    AtmosphereMultiScatterPass();
    ~AtmosphereMultiScatterPass();

    AtmosphereMultiScatterPass(const AtmosphereMultiScatterPass&) = delete;
    AtmosphereMultiScatterPass& operator=(const AtmosphereMultiScatterPass&) = delete;
    AtmosphereMultiScatterPass(AtmosphereMultiScatterPass&&) = delete;
    AtmosphereMultiScatterPass& operator=(AtmosphereMultiScatterPass&&) = delete;

 // Allocates the LUT, the uniform block and the pipeline, then bakes one frame. `settings`
 // selects the reference's cheap path or the 64-sample high-quality path.
    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& shader_directory,
                              const AtmosphereMultiScatterSettings& settings,
                              std::string* error = nullptr);

 // Re-bakes the LUT after a settings change. Returns true immediately when nothing changed.
    [[nodiscard]] bool update(rhi::Device& device,
                              const AtmosphereMultiScatterSettings& settings,
                              std::string* error = nullptr);

    [[nodiscard]] bool valid() const { return pipeline_ != nullptr && lut_ != nullptr; }
    [[nodiscard]] rhi::Texture* lut() const { return lut_.get(); }
    [[nodiscard]] const MultiScatterUniforms& uniforms() const { return uniforms_; }
    [[nodiscard]] rhi::Buffer* uniform_buffer() const { return uniforms_buffer_.get(); }

 // Releases every device object. Call before the device is destroyed.
    void destroy();

 // One-shot bake: submits the dispatch immediately and leaves the LUT in ShaderRead. The LUT
 // is a light-independent transfer, so this only needs to run once after create() and after a
 // settings change.
    [[nodiscard]] bool bake(rhi::Device& device, std::string* error = nullptr);

private:
    [[nodiscard]] bool create_pipeline(rhi::Device& device,
                                       const std::filesystem::path& shader_directory,
                                       const AtmosphereMultiScatterSettings& settings,
                                       std::string* error);

    u32 resolution_ = 0;
    AtmosphereMultiScatterSettings settings_{};
    MultiScatterUniforms uniforms_{};

    std::unique_ptr<rhi::Texture> lut_;
    std::unique_ptr<rhi::Sampler> sampler_;
    std::unique_ptr<rhi::Buffer> uniforms_buffer_;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::DescriptorSet> set_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
};

} // namespace whale::renderer
