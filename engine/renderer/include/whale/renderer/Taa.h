#pragma once

#include "whale/renderer/FrameGraph.h"
#include "whale/rhi/Device.h"

#include <array>
#include <filesystem>
#include <memory>

namespace whale::renderer {

struct TaaSettings {
    f32 sharpen = 0.10f;
    bool enabled = true;

    // v2 quality knobs. Defaults reproduce the v1 resolve exactly.
    u32 clamp_mode = 0;          // 0 legacy RGB variance, 1 YCoCg variance, 2 disabled
    u32 clamp_radius = 1;        // 1 => 3x3, 2 => 5x5 (YCoCg mode)
    f32 clamp_gamma = 1.0f;      // standard-deviation multiplier (YCoCg mode)
    bool velocity_validation = true;
    f32 max_velocity_screen = 0.25f;
    bool depth_rejection = false; // compare against the reprojected history depth
    f32 depth_edge_threshold = 0.02f;
    bool normal_rejection = false; // compare the current normal with the reprojected one
    bool spatial_fallback = false; // disoccluded pixels average the current 3x3
    u32 debug = 0;                 // 1 history, 2 rejection, 3 clamp, 4 confidence, 5 COP

    // v3 closest-occluder packing. Defaults off; `cop` implicitly enables the depth test and
    // (when normals are bound) the normal test.
    bool cop = false;
    u32 cop_radius = 1;                  // 1 => 3x3, 2 => 5x5 previous-frame taps
    f32 cop_normal_threshold = 0.9f;
    f32 cop_velocity_tolerance = 1.5f;   // pixels of guide-velocity disagreement
};

// Temporal anti-aliasing resolve. The raster forward pass writes velocity into an Rg16Float
// MRT attachment; this pass reprojects the Rgba16Float history with Catmull-Rom filtering,
// clips it to the current colour neighbourhood, and rejects out-of-screen/disoccluded pixels.
// History colour and linear depth are persistent (imported) and updated by copies so they
// survive graph rebuilds.
//
// v2 adds: velocity validation (NaN/Inf and implausible screen speed), optional history-depth
// and normal rejection, a 3x3 spatial fallback, a YCoCg variance clamp with a tunable radius,
// and a confidence debug view. The CPU mirror lives in `whale/renderer/TaaCpu.h`.
class TaaPass {
public:
    TaaPass();
    ~TaaPass();

    TaaPass(const TaaPass&) = delete;
    TaaPass& operator=(const TaaPass&) = delete;
    TaaPass(TaaPass&&) = delete;
    TaaPass& operator=(TaaPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                              const std::filesystem::path& resolve_shader);
    void destroy();
    [[nodiscard]] bool valid() const;

    // Recreates history at the current device size; the next resolve starts from scratch.
    void resize(rhi::Device& device);
    void request_reset() { reset_pending_ = true; }

    // Lens planes used only by the opt-in history-depth rejection. The defaults match the
    // engine camera; call this if the scene uses different planes.
    void set_lens(f32 near_plane, f32 far_plane) {
        near_plane_ = near_plane;
        far_plane_ = far_plane;
    }

    // Adds taa.resolve and taa.history copies. Returns the resolved colour handle, or kInvalid.
    // The base overload has no normal target (forward path); the normal-aware overload enables
    // normal rejection when `settings.normal_rejection` is set via depth/normal opt-in.
    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph, TextureHandle current,
                                             TextureHandle velocity, TextureHandle depth,
                                             const TaaSettings& settings);

    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph, TextureHandle current,
                                             TextureHandle velocity, TextureHandle depth,
                                             TextureHandle normals, const TaaSettings& settings);

private:
    static constexpr u32 kRing = 3;

    struct Params {
        f32 resolution_x = 1.0f;
        f32 resolution_y = 1.0f;
        f32 sharpen = 0.10f;
        f32 reset = 1.0f;
        f32 clamp_radius = 1.0f;
        f32 clamp_gamma = 1.0f;
        f32 clamp_mode = 0.0f;
        f32 max_velocity = 0.25f;
        f32 depth_edge_threshold = 0.02f;
        f32 spatial_fallback = 0.0f;
        f32 use_normals = 0.0f;
        f32 debug = 0.0f;
        f32 near_plane = 0.1f;
        f32 far_plane = 200.0f;
        f32 use_depth_history = 0.0f;
        f32 validate_velocity = 1.0f;
        f32 cop = 0.0f;
        f32 cop_radius = 1.0f;
        f32 cop_normal_threshold = 0.9f;
        f32 cop_velocity_tolerance = 1.5f;
    };
    static_assert(sizeof(Params) == 80);

    void record_resolve(rhi::CommandList& commands, u64 frame_index);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::Sampler> color_sampler_;
    std::unique_ptr<rhi::Sampler> point_sampler_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::unique_ptr<rhi::Texture> history_;
    std::unique_ptr<rhi::Texture> history_depth_;
    std::unique_ptr<rhi::Texture> dummy_normal_;

    std::array<std::shared_ptr<rhi::Buffer>, kRing> params_buffers_{};
    std::array<std::shared_ptr<rhi::DescriptorSet>, kRing> sets_{};
    u32 pending_resets_ = 3;
    bool reset_pending_ = true;
    bool normals_bound_ = false;
    bool debug_mask_active_ = false;
    f32 sharpen_ = 0.10f;
    TaaSettings settings_{};
    f32 near_plane_ = 0.1f;
    f32 far_plane_ = 200.0f;
    u32 width_ = 1;
    u32 height_ = 1;
};

} // namespace whale::renderer
