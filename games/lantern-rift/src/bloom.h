#pragma once

// The post chain: scene target, bloom pyramid, composite.
//
// Why an intermediate target at all: bloom needs to read the scene, and a pass cannot sample the attachment it is
// writing. The scene therefore lands in an HDR target, bloom is built from it at half resolution, and the composite
// writes the only graded image - straight into whatever target the caller hands over, so a headless capture can
// composite into an offscreen texture just as easily as into the backbuffer.

#include "whale/rhi/Device.h"

#include <filesystem>
#include <memory>

namespace lantern_rift {

struct CompositePush {
    whale::Vec4 params;  // x exposure, y bloom intensity, z grain, w vignette
    whale::Vec4 timing;  // x time, y aspect
};

class PostChain {
public:
    // `ssaa` supersamples the scene: the scene and depth targets are built at `ssaa` times the display size and the
    // composite downsamples them with a bilinear tap. This is the only anti-aliasing that works on geometry thinner
    // than a pixel - a grass blade, a twig - which is most of what this scene is made of.
    [[nodiscard]] bool create(whale::rhi::Device& device, const std::filesystem::path& shader_dir,
                              whale::u32 width, whale::u32 height, whale::rhi::TextureFormat composite_format,
                              whale::f32 ssaa = 1.0f);

    // Recreates the targets when the swapchain size changes. Returns false only when an allocation fails; the
    // caller then draws without post rather than with the wrong size.
    [[nodiscard]] bool resize(whale::rhi::Device& device, whale::u32 width, whale::u32 height);

    // The texture the scene pass renders into. Null when `create`/`resize` failed.
    [[nodiscard]] whale::rhi::Texture* scene_target() const { return scene_target_.get(); }
    [[nodiscard]] whale::rhi::Texture* depth_target() const { return depth_target_.get(); }
    // Size the scene passes must render at, which is the display size times the supersample factor.
    [[nodiscard]] whale::u32 render_width() const { return render_width_; }
    [[nodiscard]] whale::u32 render_height() const { return render_height_; }

    // Runs bright pass, both blur directions and the composite, ending with `destination` in shader-read form.
    void resolve(whale::rhi::CommandList& commands, whale::rhi::Texture& destination, const CompositePush& push);

    [[nodiscard]] bool valid() const { return scene_target_ != nullptr && composite_pipeline_ != nullptr; }

private:
    bool build_targets(whale::rhi::Device& device, whale::u32 width, whale::u32 height,
                       whale::rhi::TextureFormat composite_format);
    // The composite targets the swapchain, whose format the caller knows: a headless capture may composite into
    // a different format than a presented frame.
    bool build_pipelines(whale::rhi::Device& device, const std::filesystem::path& shader_dir,
                         whale::rhi::TextureFormat composite_format);

    whale::rhi::TextureFormat composite_format_ = whale::rhi::TextureFormat::Bgra8Srgb;
    whale::f32 ssaa_ = 1.0f;
    whale::u32 width_ = 0;
    whale::u32 render_width_ = 0;
    whale::u32 render_height_ = 0;
    whale::u32 height_ = 0;

    std::unique_ptr<whale::rhi::Texture> scene_target_;
    std::unique_ptr<whale::rhi::Texture> depth_target_;
    std::unique_ptr<whale::rhi::Texture> bloom_a_;
    std::unique_ptr<whale::rhi::Texture> bloom_b_;
    // The graded image, before anti-aliasing. The composite cannot read and write the same texture, and the edge
    // blend has to run on the display-referred result.
    std::unique_ptr<whale::rhi::Texture> graded_;
    std::unique_ptr<whale::rhi::Sampler> sampler_;

    std::unique_ptr<whale::rhi::DescriptorSetLayout> single_layout_;
    std::unique_ptr<whale::rhi::DescriptorSetLayout> double_layout_;
    std::unique_ptr<whale::rhi::DescriptorSet> prefilter_set_;
    // Two blur sets, written once: a set rewritten every frame is a set in use by a pending command buffer, which
    // the spec forbids. Each direction has its own source texture, so each direction has its own set.
    std::unique_ptr<whale::rhi::DescriptorSet> blur_set_a_;
    std::unique_ptr<whale::rhi::DescriptorSet> blur_set_b_;
    std::unique_ptr<whale::rhi::DescriptorSet> composite_set_;
    std::unique_ptr<whale::rhi::DescriptorSet> fxaa_set_;

    std::unique_ptr<whale::rhi::Pipeline> prefilter_pipeline_;
    std::unique_ptr<whale::rhi::Pipeline> blur_pipeline_;
    std::unique_ptr<whale::rhi::Pipeline> composite_pipeline_;
    std::unique_ptr<whale::rhi::Pipeline> fxaa_pipeline_;
};

} // namespace lantern_rift
