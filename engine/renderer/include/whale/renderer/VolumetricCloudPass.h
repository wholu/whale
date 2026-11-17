#pragma once

#include "whale/core/Config.h"
#include "whale/renderer/Atmosphere.h"
#include "whale/renderer/CloudNoiseVolume.h"
#include "whale/renderer/CloudSecondLight.h"
#include "whale/renderer/CloudGroundContribution.h"
#include "whale/renderer/VolumetricCloud.h"
#include "whale/rhi/Device.h"

#include <array>
#include <filesystem>
#include <memory>
#include <string>

namespace whale::renderer {

// Per-frame inputs for the half-resolution cloud trace and its full-resolution composite.
struct CloudFrameParams {
    Vec3 camera_position{};
 // Camera basis scaled for NDC: forward, right * tan(fov/2) * aspect, up * tan(fov/2).
    Vec3 camera_forward{0.0f, 0.0f, -1.0f};
    Vec3 camera_right{1.0f, 0.0f, 0.0f};
    Vec3 camera_up{0.0f, 1.0f, 0.0f};
    f32 near_plane = 0.1f;
    f32 far_plane = 1000.0f;
    SunLighting sun{};
    CloudLayerParams layer{};
 // Texture-noise mode and flipbook dimensions. Disabled keeps the procedural fBm.
    CloudNoiseParams noise{};
    f32 time = 0.0f;
 // CLOUD_PER_SAMPLE_ATMOSPHERE_TRANSMITTANCE (VolumetricCloud.usf:869-877): when on, the
 // trace re-evaluates the atmosphere transmittance at every sample and consumes the
 // outer-space illuminance instead of the on-ground one.
    bool per_sample_transmittance = false;
    f32 atmosphere_bottom_radius_km = 6360.0f;
    f32 atmosphere_top_radius_km = 6420.0f;
    f32 outer_illuminance = 0.0f;
 // CLOUD_SAMPLE_SECOND_LIGHT (VolumetricCloud.usf:626-644, 1311-1321): the scene's
 // AtmosphereLights[1] state. Absent (present=false) is the reference's default scene.
    CloudSecondLightParams light1{};
 // CLOUD_SAMPLE_LOCAL_LIGHTS (VolumetricCloud.usf:1188-1298): the scene's
 // local (point) lights and the reference's `LocalLightsShadowSampleCount`. An empty span
 // is the reference's default (NumLocalLights == 0).
    std::span<const CloudLocalLight> local_lights{};
    f32 local_lights_shadow_sample_count = 0.0f;
 // the reference's distant sky light luminance (VolumetricCloud.usf:693-714, 891-900):
 // when on, the octave-zero ambient is `distant_luminance *
 // saturate(bottom_visibility + altitude)` instead of the scalar
 // `sun_rgb * multi.y` approximation.
    bool distant_sky_light = false;
    Vec3 distant_luminance{};
 // MATERIAL_VOLUMETRIC_ADVANCED_GROUND_CONTRIBUTION
 // (VolumetricCloud.usf:913-982): material-authored in the reference, opt-in here.
    bool ground_contribution = false;
    Vec3 ground_albedo{0.4f, 0.4f, 0.4f};
};
// Half-resolution cloud ray march (compute) plus depth-aware composite into scene colour.
//
// The trace target is half the scene extent, matching the reference's volumetric tracing resolution
// (VolumetricCloudRendering.cpp:2202-2209 uses GetVolumetricTracingRTDownsampleFactor and
// TracingCoordToZbufferCoordScaleBias). The pass is opt-in: when create() fails the caller keeps
// the previous frame path unchanged.
class VolumetricCloudPass {
public:
 // Maximum RHI frames in flight; the sample passes frame_index() % kFramesInFlight.
    static constexpr u32 kFramesInFlight = 3;

    VolumetricCloudPass();
    ~VolumetricCloudPass();

    VolumetricCloudPass(const VolumetricCloudPass&) = delete;
    VolumetricCloudPass& operator=(const VolumetricCloudPass&) = delete;
    VolumetricCloudPass(VolumetricCloudPass&&) = delete;
    VolumetricCloudPass& operator=(VolumetricCloudPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& shader_directory,
                              u32 width, u32 height, std::string* error = nullptr);

 // Reallocates the half-resolution targets when the scene extent changes. Safe to call every
 // graph rebuild; returns true immediately when the extent is unchanged.
    [[nodiscard]] bool resize(rhi::Device& device, u32 width, u32 height,
                              std::string* error = nullptr);

    [[nodiscard]] bool valid() const {
        return trace_pipeline_ != nullptr && composite_pipeline_ != nullptr &&
               cloud_color_ != nullptr && cloud_depth_ != nullptr;
    }
    [[nodiscard]] rhi::Texture* cloud_color() { return cloud_color_.get(); }
    [[nodiscard]] rhi::Texture* cloud_depth() { return cloud_depth_.get(); }
    [[nodiscard]] u32 trace_width() const { return trace_width_; }
    [[nodiscard]] u32 trace_height() const { return trace_height_; }

 // Releases every device object. Call before the device is destroyed.
    void destroy();

 // Binds the full-resolution scene depth/colour sampled by the trace and composite. Call after
 // a graph (re)build, while the device is idle.
    void set_targets(rhi::Device& device, rhi::Texture& scene_depth, rhi::Texture& scene_color);

 // Binds the baked cloud noise volume to binding 4 of every frame slot. Until this is called
 // the pass keeps its own 1x1 white fallback, so mode 0 never samples an unbound descriptor.
    void set_noise_texture(rhi::Device& device, rhi::Texture& texture, rhi::Sampler& sampler);

 // Binds the baked transmittance LUT to binding 5 of every frame slot for the per-sample
 // atmosphere transmittance permutation (VolumetricCloud.usf:869-873). Until this is called
 // the pass keeps a 1x1 white fallback, which leaves the term at 1.
    void set_transmittance_lut(rhi::Device& device, rhi::Texture& texture);

 // Writes the per-frame uniform block. frame is the caller's frame slot modulo kFramesInFlight.
    void update(rhi::Device& device, u32 frame, const CloudFrameParams& params);

    void record_trace(rhi::CommandList& commands, u32 frame);
    void record_composite(rhi::CommandList& commands, u32 frame);

private:
    [[nodiscard]] bool create_targets(rhi::Device& device, u32 width, u32 height,
                                      std::string* error);
    void rebind_targets();

    u32 width_ = 0;
    u32 height_ = 0;
    u32 trace_width_ = 0;
    u32 trace_height_ = 0;
    u32 frames_in_flight_ = 0;

    std::unique_ptr<rhi::Texture> cloud_color_;
    std::unique_ptr<rhi::Texture> cloud_depth_;
    std::unique_ptr<rhi::Sampler> sampler_;
 // Keeps binding 4 valid when the caller never supplies a baked volume.
    std::unique_ptr<rhi::Texture> noise_fallback_;
    std::unique_ptr<rhi::Sampler> noise_fallback_sampler_;
 // Keeps binding 5 valid until the sky pass hands over its transmittance LUT.
    std::unique_ptr<rhi::Texture> transmittance_fallback_;

    std::unique_ptr<rhi::DescriptorSetLayout> trace_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> composite_layout_;
    std::array<std::unique_ptr<rhi::Buffer>, kFramesInFlight> uniforms_;
 // Per-frame permutation state the dispatcher reads in record_trace().
    std::array<bool, kFramesInFlight> frame_per_sample_{};
    std::array<bool, kFramesInFlight> frame_second_light_{};
    std::array<bool, kFramesInFlight> frame_local_lights_{};
    std::array<bool, kFramesInFlight> frame_distant_light_{};
    std::array<bool, kFramesInFlight> frame_ground_contribution_{};
    std::array<std::unique_ptr<rhi::DescriptorSet>, kFramesInFlight> trace_sets_;
    std::array<std::unique_ptr<rhi::DescriptorSet>, kFramesInFlight> composite_sets_;

    std::unique_ptr<rhi::Pipeline> trace_pipeline_;
 // The per-sample atmosphere transmittance permutation of the same trace.
    std::unique_ptr<rhi::Pipeline> trace_per_sample_pipeline_;
 // The second-atmosphere-light permutation (defines both macros).
    std::unique_ptr<rhi::Pipeline> trace_second_light_pipeline_;
    std::unique_ptr<rhi::Pipeline> composite_pipeline_;
};

} // namespace whale::renderer
