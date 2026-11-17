#pragma once

#include "whale/core/Config.h"

#include <filesystem>
#include <memory>

struct ImDrawData;

namespace whale::rhi {
class Buffer;
class CommandList;
class DescriptorSet;
class DescriptorSetLayout;
class Device;
class Pipeline;
class Sampler;
class Texture;
} // namespace rhi

namespace whale::ui {

// Renders ImGui into a private Rgba8Unorm target and composites it onto the swapchain.
//
// Why the extra target: ImGui colors are display-referred sRGB values and its Vulkan
// backend writes them unmodified. Drawing directly into our Bgra8Srgb swapchain would
// make the hardware encode them a second time and wash out mid-gray. The UI target is
// UNORM, so ImGui writes its values verbatim; the composite decodes RGB to linear before
// blending into the sRGB swapchain (which re-encodes on write). When the swapchain is
// UNORM the composite copies values unchanged.
class UiRenderer {
public:
    UiRenderer();
    ~UiRenderer();

    UiRenderer(const UiRenderer&) = delete;
    UiRenderer& operator=(const UiRenderer&) = delete;

    [[nodiscard]] bool create(rhi::Device& device, const std::filesystem::path& shader_directory);
    void destroy();

    // Records the ImGui pass and the composite. `target_width`/`target_height` are the
    // framebuffer dimensions ImGui used (DisplaySize * FramebufferScale); 0 uses the
    // swapchain extent. Keep them in sync so DPI changes never crop or offset the UI.
    void render(rhi::CommandList& commands, ImDrawData* draw_data, u32 target_width = 0,
                u32 target_height = 0);

    // Debug escape hatch: flips the composite V coordinate. ImGui's Vulkan projection and
    // this composite both use top-left, so the default is false.
    void set_flip_y(bool flip);

    [[nodiscard]] rhi::Texture* target() const;
    [[nodiscard]] bool valid() const;

private:
    [[nodiscard]] bool ensure_target(u32 width, u32 height);
    void upload_params();

    rhi::Device* device_ = nullptr;
    std::unique_ptr<rhi::DescriptorSetLayout> layout_;
    std::unique_ptr<rhi::DescriptorSet> set_;
    std::unique_ptr<rhi::Buffer> params_;
    std::unique_ptr<rhi::Sampler> sampler_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::unique_ptr<rhi::Texture> ui_target_;
    u32 width_ = 0;
    u32 height_ = 0;
    bool srgb_target_ = false;
    bool flip_y_ = true;
};

} // namespace whale::ui
