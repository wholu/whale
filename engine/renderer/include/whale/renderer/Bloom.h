#pragma once

#include "whale/renderer/FrameGraph.h"
#include "whale/rhi/Device.h"

#include <filesystem>
#include <memory>

namespace whale::renderer {

struct BloomConfig {
    u32 levels = 6;
    f32 threshold = 1.0f;
    f32 knee = 0.5f;
};

// Dual-filter bloom: threshold at half resolution in exposure space, a 13-tap downsample chain,
// then a tent-filtered upsample chain. The result is sampled by the tonemap pass, never added
// twice. All targets are Rg11b10Float; inputs are sanitized because that format has no sign and
// no NaN/Inf encodings.
class BloomPass {
public:
    BloomPass();
    ~BloomPass();

    BloomPass(const BloomPass&) = delete;
    BloomPass& operator=(const BloomPass&) = delete;
    BloomPass(BloomPass&&) = default;
    BloomPass& operator=(BloomPass&&) = default;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                              const std::filesystem::path& setup_shader,
                              const std::filesystem::path& down_shader,
                              const std::filesystem::path& up_shader);

    // Adds the half-res chain to `graph`. `source` is HDR in exposure space; `exposure` is the
    // 1x1 Rg16Float adaptation texture. Returns the bloom texture the tonemap samples, or
    // kInvalid when the pass is not usable.
    [[nodiscard]] TextureHandle add_to_graph(FrameGraph& graph, TextureHandle source,
                                             TextureHandle exposure, const BloomConfig& config);

    // Valid 1x1 black texture so tonemap can keep a stable descriptor layout when bloom is off.
    [[nodiscard]] rhi::Texture& black_texture() const;
    [[nodiscard]] bool valid() const;

private:
    struct PassParams {
        f32 texel_x = 0.0f;
        f32 texel_y = 0.0f;
        f32 threshold = 1.0f;
        f32 knee = 0.5f;
    };
    static_assert(sizeof(PassParams) == 16);

    struct BoundPass {
        std::shared_ptr<rhi::Buffer> params;
        std::shared_ptr<rhi::DescriptorSet> set;
    };

    [[nodiscard]] BoundPass bind_pass(const rhi::Texture& first, const rhi::Texture& second,
                                      const PassParams& params);

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::Sampler> sampler_;
    std::unique_ptr<rhi::Pipeline> setup_pipeline_;
    std::unique_ptr<rhi::Pipeline> down_pipeline_;
    std::unique_ptr<rhi::Pipeline> up_pipeline_;
    std::unique_ptr<rhi::Texture> black_;
};

} // namespace whale::renderer
