#pragma once

#include "whale/renderer/FrameGraph.h"
#include "whale/rhi/Device.h"

#include <array>
#include <cmath>
#include <filesystem>
#include <memory>

namespace whale::renderer {


// cannot read the live exposure buffer must use the previous frame's exposure.
// Whale has no GLES, so this is a host-side selection rule: pixel stages keep
// the live exposure, vertex/simulation stages take frame N-1.
enum class ExposureSourceStage { Pixel, NonPixel };

[[nodiscard]] inline f32 select_exposure_value(f32 current_exposure, f32 previous_exposure,
                                               ExposureSourceStage stage,
                                               bool use_previous_when_non_pixel) noexcept {
    if (stage == ExposureSourceStage::NonPixel && use_previous_when_non_pixel) {
        return std::isfinite(previous_exposure) ? previous_exposure : 1.0f;
    }
    return current_exposure;
}

struct ExposureSettings {
    f32 key = 0.18f;
    f32 speed_up = 3.0f;
    f32 speed_down = 1.0f;
    f32 compensation = 0.0f;
    f32 manual_ev100 = 0.0f;
    f32 manual_compensation = 1.2f;
    // Histogram metering. 0 disables the histogram path (the default mean reduction is used).
    // Values in (0,1] select that cumulative percentile of the log-luminance histogram.
    f32 percentile = 0.0f;
};

// Automatic exposure: a raster log-luminance reduction chain feeds a 1x1 adaptation pass. The
// adapted exposure is ping-ponged through a persistent 1x1 Rg16Float pair (r = log2 exposure).
// Manual mode returns a fixed 1x1 texture, so tonemap/bloom always sample the same kind of input.
//
// The luminance chain is made of FrameGraph transients; exposure current/next are imported and
// survive graph rebuilds. No compute is required, so M7 stays raster-only.
class AutoExposure {
public:
    AutoExposure();
    ~AutoExposure();

    AutoExposure(const AutoExposure&) = delete;
    AutoExposure& operator=(const AutoExposure&) = delete;
    AutoExposure(AutoExposure&&) = delete;
    AutoExposure& operator=(AutoExposure&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                              const std::filesystem::path& first_shader,
                              const std::filesystem::path& reduce_shader,
                              const std::filesystem::path& adapt_shader, f32 manual_exposure,
                              const std::filesystem::path& histogram_shader = {},
                              const std::filesystem::path& percentile_shader = {});
    // Releases GPU objects explicitly; call before Device::destroy().
    void destroy();
    [[nodiscard]] bool valid() const;

    void set_mode(bool automatic) { automatic_ = automatic; }
    [[nodiscard]] bool automatic() const { return automatic_; }
    void set_delta_time(f32 dt) { delta_time_ = dt; }
    void request_reset() { reset_pending_ = true; }
    // Re-uploads the manual fallback and resets the adaptation history.
    void reset(rhi::Device& device, f32 manual_exposure);

    // Adds luminance/adapt/copy passes when automatic, or imports the manual texture. Returns
    // the exposure texture handle the tonemap and bloom must sample.
    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph, TextureHandle scene,
                                             const ExposureSettings& settings);

    // Optional 8-bit debug readback ring: capture once per frame, read a slot that already
    // retired. Never stalls the queue.
    [[nodiscard]] bool capture(rhi::Device& device, u32 frame_index);
    [[nodiscard]] bool read_debug(u32 frame_index, f32& exposure, f32& average_log_luminance) const;

private:
    static constexpr u32 kRing = 3;

    struct LuminanceParams {
        i32 source_width = 0;
        i32 source_height = 0;
        i32 target_width = 0;
        i32 target_height = 0;
    };
    static_assert(sizeof(LuminanceParams) == 16);

    struct AdaptParams {
        f32 delta_time = 0.0f;
        f32 key = 0.18f;
        f32 speed_up = 3.0f;
        f32 speed_down = 1.0f;
        f32 compensation = 0.0f;
        f32 manual_log = -0.26f;
        f32 reset = 0.0f;
        f32 metering = 0.0f; // 0 = mean log luminance, 1 = histogram percentile
    };
    static_assert(sizeof(AdaptParams) == 32);

    struct PercentileParams {
        f32 percentile = 0.0f;
        f32 min_log2 = 0.0f;
        f32 max_log2 = 0.0f;
        f32 bin_count = 0.0f;
    };
    static_assert(sizeof(PercentileParams) == 16);

    struct BoundPass {
        std::shared_ptr<rhi::Buffer> params;
        std::shared_ptr<rhi::DescriptorSet> set;
    };

    [[nodiscard]] BoundPass bind_texture(const rhi::Texture& texture, const LuminanceParams& params);
    void record_adapt(rhi::CommandList& commands, u64 frame_index);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> luminance_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> adapt_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> histogram_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> percentile_layout_;
    std::unique_ptr<rhi::Sampler> sampler_;
    std::unique_ptr<rhi::Pipeline> first_pipeline_;
    std::unique_ptr<rhi::Pipeline> reduce_pipeline_;
    std::unique_ptr<rhi::Pipeline> adapt_pipeline_;
    std::unique_ptr<rhi::Pipeline> histogram_pipeline_;
    std::unique_ptr<rhi::Pipeline> percentile_pipeline_;

    std::unique_ptr<rhi::Texture> exposure_current_;
    std::unique_ptr<rhi::Texture> exposure_next_;
    std::unique_ptr<rhi::Texture> manual_texture_;
    // Persistent 1x1 Rgba16Float: r = metered log2 luminance at the selected percentile.
    std::unique_ptr<rhi::Texture> percentile_texture_;
    std::unique_ptr<rhi::Buffer> histogram_buffer_;
    std::array<std::unique_ptr<rhi::Buffer>, kRing> debug_buffers_{};

    std::array<std::shared_ptr<rhi::Buffer>, kRing> adapt_buffers_{};
    std::array<std::shared_ptr<rhi::DescriptorSet>, kRing> adapt_sets_{};
    u32 reset_frames_ = 0;
    f32 key_ = 0.18f;
    f32 speed_up_ = 3.0f;
    f32 speed_down_ = 1.0f;
    f32 compensation_ = 0.0f;

    bool automatic_ = true;
    bool reset_pending_ = true;
    f32 delta_time_ = 1.0f / 60.0f;
    f32 manual_log_ = -0.26f;
    f32 metering_ = 0.0f;
};

} // namespace whale::renderer
