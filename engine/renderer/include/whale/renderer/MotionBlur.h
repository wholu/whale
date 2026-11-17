#pragma once

#include "whale/renderer/FrameGraph.h"
#include "whale/rhi/Device.h"

#include <filesystem>
#include <memory>

namespace whale::renderer {

struct MotionBlurSettings {
    f32 shutter = 0.5f;     // fraction of a frame the shutter is open
    f32 max_pixels = 32.0f; // clamp on screen-space velocity
    u32 taps = 8;
};

// Velocity-based camera motion blur.
//
// Three passes, matching the reference PostProcessMotionBlur: a 16x16 tile reduction keeps the longest
// velocity in each tile, then a gather pass takes eight taps along the vector. The reduction is
// separable, so a 16x16 tile costs a 16x1 horizontal pass plus a 1x16 vertical pass instead of
// 256 taps per output texel. 16 matches the reference's kMotionBlurFilterTileSize.
class MotionBlurPass {
public:
    MotionBlurPass();
    ~MotionBlurPass();

    MotionBlurPass(const MotionBlurPass&) = delete;
    MotionBlurPass& operator=(const MotionBlurPass&) = delete;
    MotionBlurPass(MotionBlurPass&&) = delete;
    MotionBlurPass& operator=(MotionBlurPass&&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                              const std::filesystem::path& tile_shader,
                              const std::filesystem::path& blur_shader);

 // Adds motion_blur.tile_x, motion_blur.tile_y and motion_blur. Returns the full-resolution
 // Rgba16Float result, or kInvalid when the pass cannot be built.
    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph, TextureHandle source,
                                             TextureHandle velocity,
                                             const MotionBlurSettings& settings);

    [[nodiscard]] bool valid() const;

 // Releases every device object. Call before the device is destroyed; the destructor does not
 // have access to a valid device once it is gone.
    void destroy();

    static constexpr u32 kTileSize = 16;

private:
    struct TileParams {
        f32 texel_x = 0.0f;
        f32 texel_y = 0.0f;
        u32 horizontal = 1;
        u32 pad = 0;
    };
    static_assert(sizeof(TileParams) == 16);

    struct BlurParams {
        f32 width = 0.0f;
        f32 height = 0.0f;
        f32 max_pixels = 32.0f;
        f32 shutter = 0.5f;
        u32 taps = 8;
        u32 pad[3] = {0, 0, 0};
    };
    static_assert(sizeof(BlurParams) == 32);

    struct BoundPass {
        std::shared_ptr<rhi::Buffer> params;
        std::shared_ptr<rhi::DescriptorSet> set;
    };

    [[nodiscard]] BoundPass bind_tile(const rhi::Texture& velocity, const TileParams& params);
    [[nodiscard]] BoundPass bind_blur(const rhi::Texture& source, const rhi::Texture& tiles,
                                      const BlurParams& params);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> tile_layout_;
    std::unique_ptr<rhi::DescriptorSetLayout> blur_layout_;
    std::unique_ptr<rhi::Sampler> sampler_;
    std::unique_ptr<rhi::Pipeline> tile_pipeline_;
    std::unique_ptr<rhi::Pipeline> blur_pipeline_;
};

} // namespace whale::renderer
