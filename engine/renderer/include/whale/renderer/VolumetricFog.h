#pragma once

#include "whale/core/Config.h"
#include "whale/renderer/Atmosphere.h"
#include "whale/renderer/LocalFogVolume.h"
#include "whale/renderer/VolumetricFogFilter.h"
#include "whale/rhi/Device.h"

#include <array>
#include <filesystem>
#include <memory>
#include <string>

namespace whale::renderer {

// Per-frame inputs for the fog volume and its composite.
struct FogFrameParams {
    Vec3 camera_position{};
    // Camera basis scaled for NDC: forward, right * tan(fov/2) * aspect, up * tan(fov/2).
    Vec3 camera_forward{0.0f, 0.0f, -1.0f};
    Vec3 camera_right{1.0f, 0.0f, 0.0f};
    Vec3 camera_up{0.0f, 1.0f, 0.0f};
    f32 near_plane = 0.1f;
    f32 far_plane = 1000.0f;
    SunLighting sun{};
    HeightFogParams fog{};
    FroxelGrid grid{};
    bool volumetric = true;
    f32 time = 0.0f;
    // Local fog volume tuning; the per-volume data arrives through the update() view pointer.
    f32 local_fog_global_start = 10.0f;
    f32 local_fog_max_density = 1.0f;
    // Froxel filtering quality for the composite's volume lookup, matching
    // `r.VolumetricFog.Filtering.Quality` ladder. 0 trilinear
    // (the original math, byte-identical), 1 bicubic (cubic XY, Z at the original depth
    // coordinate), 2 tricubic (cubic XY and Z). Opt-in: the default keeps every existing
    // caller on the trilinear path, and an out-of-range request is clamped, never
    // wrapped.
    u32 filtering_quality = 0;
};

// Host-upload guard for `FogFrameParams::sun.direction`. A zero, near-zero or non-finite vector
// falls back to +Y, so the fog uniform block never carries NaN. Exposed for the regression test.
[[nodiscard]] Vec3 fog_sun_direction(const Vec3& direction);

// Low-resolution height-fog volume (froxel atlas, compute) plus the full-resolution composite.
// The composite has an analytic height-fog fallback, so the pass still works on devices without
// RGBA16F storage images; in that case volumetric_supported() is false and only the composite
// runs.
class VolumetricFogPass {
public:
    // Maximum RHI frames in flight. The sample passes its active frame slot (frame_index() %
    // Device::frames_in_flight()); slots above the active count stay unallocated and unused.
    static constexpr u32 kFramesInFlight = 3;

    VolumetricFogPass();
    ~VolumetricFogPass();

    VolumetricFogPass(const VolumetricFogPass&) = delete;
    VolumetricFogPass& operator=(const VolumetricFogPass&) = delete;
    VolumetricFogPass(VolumetricFogPass&&) = delete;
    VolumetricFogPass& operator=(VolumetricFogPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& shader_directory,
                              const FroxelGrid& grid = {}, std::string* error = nullptr);
    [[nodiscard]] bool valid() const { return composite_pipeline_ != nullptr; }
    [[nodiscard]] bool volumetric_supported() const { return compute_pipeline_ != nullptr; }
    [[nodiscard]] rhi::Texture* atlas() { return atlas_.get(); }

    // Releases every device object. Call before the device is destroyed.
    void destroy();

    // Binds the scene depth and color that the composite reads. Call after a graph (re)build,
    // while the device is idle; the depth/HDR transients are recreated on resize.
    void set_targets(rhi::Device& device, rhi::Texture& depth, rhi::Texture& color);

    // Writes the per-frame uniform block and the optional local-fog record/tile buffers. frame is
    // the caller's frame slot modulo kFramesInFlight. `local_fog` may be null; when non-null its
    // records are only uploaded if the volumetric march is active.
    void update(rhi::Device& device, u32 frame, const FogFrameParams& params,
                const local_fog::View* local_fog = nullptr);

    void record_volume(rhi::CommandList& commands, u32 frame);
    void record_composite(rhi::CommandList& commands, u32 frame);

private:
    FroxelGrid grid_{};
    std::unique_ptr<rhi::Texture> atlas_;
    std::unique_ptr<rhi::Sampler> sampler_;

    std::unique_ptr<rhi::DescriptorSetLayout> compute_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> composite_layout_;
    std::array<std::unique_ptr<rhi::Buffer>, kFramesInFlight> uniforms_;
    std::array<std::unique_ptr<rhi::DescriptorSet>, kFramesInFlight> compute_sets_;
    std::array<std::unique_ptr<rhi::DescriptorSet>, kFramesInFlight> composite_sets_;
    std::array<std::unique_ptr<rhi::Buffer>, kFramesInFlight> local_fog_records_;
    std::array<std::unique_ptr<rhi::Buffer>, kFramesInFlight> local_fog_tiles_;

    std::unique_ptr<rhi::Pipeline> compute_pipeline_;
    std::unique_ptr<rhi::Pipeline> composite_pipeline_;
};

} // namespace whale::renderer
