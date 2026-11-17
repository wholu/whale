#pragma once

#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/PostReference.h"
#include "whale/rhi/Device.h"

#include <filesystem>
#include <memory>
#include <vector>

namespace whale::renderer {

// Grading LUT pass.
//
// The 32^3 grading volume is baked on the CPU into a 1024x32 RGBA8 strip (the reference's 2D unwrap of a
// 3D LUT) and sampled with a log-shaper index so scene-referred HDR survives an 8-bit LUT. The
// bake and the sample use the same equations as the CPU oracle in PostReference.h, which is what
// makes the decode test exact rather than approximate.
class ColorGradingPass {
public:
    ColorGradingPass();
    ~ColorGradingPass();

    ColorGradingPass(const ColorGradingPass&) = delete;
    ColorGradingPass& operator=(const ColorGradingPass&) = delete;
    ColorGradingPass(ColorGradingPass&&) = delete;
    ColorGradingPass& operator=(ColorGradingPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                              const std::filesystem::path& grade_shader,
                              u32 lut_size = kGradingLutSize);

 // Re-bakes and uploads the LUT when the parameters change. Returns false only when the
 // texture upload fails.
    [[nodiscard]] bool set_params(const ColorGradingParams& params);
    [[nodiscard]] const ColorGradingParams& params() const { return params_; }

    [[nodiscard]] rhi::Texture& lut_texture() const { return *lut_; }
    [[nodiscard]] u32 lut_size() const { return lut_size_; }

 // Adds post.grade. Returns the full-resolution graded HDR, or kInvalid.
    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph, TextureHandle source);

    [[nodiscard]] bool valid() const;

 // Releases every device object. Call before the device is destroyed.
    void destroy();

 // Exposed for the decode test: the exact strip the GPU samples.
    [[nodiscard]] const std::vector<u8>& lut_bytes() const { return lut_bytes_; }

private:
    struct GradeParams {
        f32 lut_size = static_cast<f32>(kGradingLutSize);
        f32 black_offset = 0.0f;
        f32 enabled = 1.0f;
        f32 pad = 0.0f;
    };
    static_assert(sizeof(GradeParams) == 16);

    [[nodiscard]] bool upload_lut();

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::Sampler> sampler_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::unique_ptr<rhi::Texture> lut_;
    std::vector<u8> lut_bytes_;
    ColorGradingParams params_{};
    u32 lut_size_ = kGradingLutSize;
    bool lut_dirty_ = true;
};

} // namespace whale::renderer
