#pragma once

#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/renderer/Atmosphere.h"
#include "whale/renderer/AtmosphereMultiScatterPass.h"
#include "whale/rhi/Device.h"

#include <array>
#include <filesystem>
#include <memory>
#include <string>

namespace whale::renderer {

// std140 block shared with shaders/glsl/include/cloud_sky_ao.glsl (80 bytes).
//
// The visible sky pass samples the cloud SkyAO map through the same ground-anchored ortho frame
// the trace used. `params.z` is the enabled flag: a zeroed block makes the shader return 1
// before touching the matrix or texture, so the disabled path stays a descriptor-level no-op.
struct SkyAOUniforms {
    Mat4 world_to_light_clip;
    Vec4 params; // x far depth km, y strength, z enabled, w sample reference altitude m
};
static_assert(sizeof(SkyAOUniforms) == 80, "SkyAOUniforms must match std140");

// R10 sky atmosphere resources: a Bruneton transmittance LUT baked once, a per-frame sky-view
// LUT, and the visible sky pipeline. The sky-view LUT is parameterised by camera height and sun
// direction only, so changing the time of day does not rebuild the frame graph.
struct SkyAtmosphereDesc {
    u32 transmittance_width = 256;
    u32 transmittance_height = 64;
    u32 skyview_width = 192;
    u32 skyview_height = 104;
 // Pipeline formats of the visible sky pass. Defaults match the PBR sample's HDR + velocity
 // MRT; a caller with a different target supplies its own.
    rhi::TextureFormat color_format = rhi::TextureFormat::Rgba16Float;
    rhi::TextureFormat color_format1 = rhi::TextureFormat::Rg16Float;
    u32 color_attachment_count = 2;
    bool depth_attachment = true;
};

class SkyAtmospherePass {
public:
    SkyAtmospherePass();
    ~SkyAtmospherePass();

    SkyAtmospherePass(const SkyAtmospherePass&) = delete;
    SkyAtmospherePass& operator=(const SkyAtmospherePass&) = delete;
    SkyAtmospherePass(SkyAtmospherePass&&) = delete;
    SkyAtmospherePass& operator=(SkyAtmospherePass&&) = delete;

 // camera_layout is set 0 of the visible sky pass (camera + view UBOs). The same layout is
 // used to bake the sky-view LUT, so the caller binds its per-frame camera set to both.
    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& shader_directory,
                              const rhi::DescriptorSetLayout& camera_layout,
                              const SkyAtmosphereDesc& desc = {}, std::string* error = nullptr);

 // One-shot bake of the transmittance LUT. Atmosphere parameters are compile-time constants,
 // so this only needs to run once after create().
    [[nodiscard]] bool bake_transmittance(rhi::Device& device, std::string* error = nullptr);

    [[nodiscard]] bool valid() const { return sky_pipeline_ != nullptr && transmittance_ && skyview_; }
    [[nodiscard]] rhi::Texture* transmittance() { return transmittance_.get(); }
    [[nodiscard]] rhi::Texture* skyview() { return skyview_.get(); }
    [[nodiscard]] u32 skyview_width() const { return desc_.skyview_width; }
    [[nodiscard]] u32 skyview_height() const { return desc_.skyview_height; }

 // Releases every device object. Call before the device is destroyed.
    void destroy();

 // Binds the sky-view bake pipeline and both descriptor sets. The caller sets viewport/scissor
 // and owns the graph pass that writes skyview(). `frame` selects the per-frame atmosphere set,
 // exactly like record_sky: the bake reads the same SkyAO and multi-scattering bindings.
    void record_skyview(rhi::CommandList& commands, const rhi::DescriptorSet& camera_set, u32 frame);
 // Binds the visible sky pipeline and both descriptor sets. The caller sets viewport/scissor.
 // `frame` selects the per-frame atmosphere set; pass device.frame_index() % frames_in_flight().
    void record_sky(rhi::CommandList& commands, const rhi::DescriptorSet& camera_set, u32 frame);

 // Writes the SkyAO consumer block for one frame slot. When `enabled` is false the block is
 // zeroed, which makes the shader's `params.z > 0` early-out return full visibility.
    void update_sky_ao(u32 frame, const SkyAOUniforms& uniforms);
 // Binds the filtered SkyAO map into every frame slot. nullptr restores the 1x1 white fallback
 // used while the feature is off or while the filter output is being reallocated.
    void set_sky_ao_map(rhi::Texture* map);
 // Binds the multiple-scattering LUT into the sky-view bake set and every per-frame atmosphere
 // slot. nullptr restores a 1x1 black texel, whose zero transfer makes the lane a no-op.
    void set_multiscatter_lut(rhi::Texture* lut);
 // Writes the multiple-scattering consumer block: sample count, high-quality switch, the
 // light-independent factor and the reference's ground albedo.
    void update_multiscatter(const MultiScatterUniforms& uniforms);
    [[nodiscard]] u32 frames_in_flight() const { return frames_in_flight_; }

private:
    static constexpr u32 kFramesInFlight = 3;

    SkyAtmosphereDesc desc_{};
    std::unique_ptr<rhi::Texture> transmittance_;
    std::unique_ptr<rhi::Texture> skyview_;
    std::unique_ptr<rhi::Sampler> sampler_;
 // 1x1 white texel bound to set 1 binding 2 while SkyAO is disabled.
    std::unique_ptr<rhi::Texture> sky_ao_fallback_;
 // 1x1 black texel bound to set 1 binding 4 while multiple scattering is disabled: a zero
 // transfer makes the shader's term vanish without a permutation.
    std::unique_ptr<rhi::Texture> multiscatter_fallback_;
    u32 frames_in_flight_ = 1;

 // Transmittance LUT and sky-view bake: bindings 0 (transmittance LUT), 2/3 (cloud SkyAO map and
 // block), 4/5 (multiple-scattering LUT and block). The visible sky pass also uses 1, so one
 // layout serves both pipelines and no binding can move under a caller.
    std::unique_ptr<rhi::DescriptorSetLayout> atmosphere_layout_;
    std::array<std::unique_ptr<rhi::Buffer>, kFramesInFlight> sky_ao_uniforms_;
    std::array<std::unique_ptr<rhi::Buffer>, kFramesInFlight> multiscatter_uniforms_;
    std::array<std::unique_ptr<rhi::DescriptorSet>, kFramesInFlight> atmosphere_sets_;

    std::unique_ptr<rhi::Pipeline> transmittance_pipeline_;
    std::unique_ptr<rhi::Pipeline> skyview_pipeline_;
    std::unique_ptr<rhi::Pipeline> sky_pipeline_;
};

} // namespace whale::renderer
