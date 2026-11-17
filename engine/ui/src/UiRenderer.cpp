#include "whale/ui/UiRenderer.h"

#include "whale/core/Log.h"
#include "whale/rhi/Device.h"

#include <imgui.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <span>
#include <vector>

namespace whale::ui {
namespace {

struct CompositeParams {
    // x != 0: decode the UNORM UI target from sRGB to linear before writing to an sRGB
    // swapchain (the hardware re-encodes). x == 0: the swapchain is UNORM, copy as-is.
    f32 srgb_target = 0.0f;
    // y != 0: flip the composite V coordinate (debug only).
    f32 flip_y = 0.0f;
    f32 pad[2] = {0.0f, 0.0f};
};
static_assert(sizeof(CompositeParams) == 16, "CompositeParams must match std140");

std::vector<u8> read_binary_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamsize size = file.tellg();
    if (size <= 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> data(static_cast<std::size_t>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

} // namespace

UiRenderer::UiRenderer() = default;
UiRenderer::~UiRenderer() = default;

bool UiRenderer::create(rhi::Device& device, const std::filesystem::path& shader_directory) {
    device_ = &device;
    srgb_target_ = device.swapchain_format() == rhi::TextureFormat::Bgra8Srgb ||
                   device.swapchain_format() == rhi::TextureFormat::Rgba8Srgb;

    const std::vector<u8> vertex_code = read_binary_file(shader_directory / "fullscreen.vert.spv");
    const std::vector<u8> fragment_code = read_binary_file(shader_directory / "ui_composite.frag.spv");
    if (vertex_code.empty() || fragment_code.empty()) {
        WHALE_LOG_ERROR("ui", "failed to read the UI composite shaders in '{}'",
                      shader_directory.string());
        return false;
    }

    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    layout_ = device.create_descriptor_set_layout(bindings);
    params_ = device.create_buffer(nullptr, sizeof(CompositeParams), rhi::BufferUsage::Uniform);
    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(sampler_desc);
    if (!layout_ || !params_ || !sampler_) {
        WHALE_LOG_ERROR("ui", "failed to create composite resources");
        return false;
    }

    const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
    rhi::PipelineDesc pipeline_desc;
    pipeline_desc.vertex_spirv = vertex_code;
    pipeline_desc.fragment_spirv = fragment_code;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.vertex_stride = 0;
    pipeline_desc.depth_test = false;
    pipeline_desc.depth_write = false;
    pipeline_desc.cull_back_faces = false;
    pipeline_desc.use_swapchain_format = true;
    pipeline_desc.depth_attachment = true;
    pipeline_desc.alpha_blend = true;
    pipeline_ = device.create_pipeline(pipeline_desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("ui", "failed to create the UI composite pipeline");
        return false;
    }

    if (!ensure_target(0, 0)) {
        return false;
    }
    set_ = device.create_descriptor_set(*layout_);
    if (!set_) {
        WHALE_LOG_ERROR("ui", "failed to allocate the UI composite descriptor set");
        return false;
    }
    upload_params();
    set_->write_uniform_buffer(0, *params_, sizeof(CompositeParams));
    set_->write_combined_image_sampler(1, *ui_target_, *sampler_);
    return true;
}

void UiRenderer::upload_params() {
    if (!params_) {
        return;
    }
    CompositeParams params;
    params.srgb_target = srgb_target_ ? 1.0f : 0.0f;
    params.flip_y = flip_y_ ? 1.0f : 0.0f;
    params_->write(&params, sizeof(params));
}

void UiRenderer::set_flip_y(bool flip) {
    flip_y_ = flip;
    upload_params();
}

void UiRenderer::destroy() {
    set_.reset();
    ui_target_.reset();
    pipeline_.reset();
    sampler_.reset();
    params_.reset();
    layout_.reset();
    device_ = nullptr;
    width_ = 0;
    height_ = 0;
}

bool UiRenderer::ensure_target(u32 width, u32 height) {
    if (device_ == nullptr) {
        return false;
    }
    width = std::max(1u, width != 0 ? width : device_->width());
    height = std::max(1u, height != 0 ? height : device_->height());
    if (ui_target_ != nullptr && width == width_ && height == height_) {
        return true;
    }

    // This runs at most once per real size change, never per frame. The previous target may
    // still be referenced by in-flight submissions and a cached ImGui descriptor.
    device_->wait_idle();
    rhi::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.format = rhi::TextureFormat::Rgba8Unorm;
    desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    desc.name = "ui_target";
    auto target = device_->create_texture(desc);
    if (!target) {
        WHALE_LOG_ERROR("ui", "failed to create the {}x{} UI target", width, height);
        return false;
    }
    ui_target_ = std::move(target);
    width_ = width;
    height_ = height;

    if (set_ && layout_ && sampler_) {
        auto next = device_->create_descriptor_set(*layout_);
        if (!next) {
            WHALE_LOG_ERROR("ui", "failed to reallocate the UI composite descriptor set");
            return false;
        }
        next->write_uniform_buffer(0, *params_, sizeof(CompositeParams));
        next->write_combined_image_sampler(1, *ui_target_, *sampler_);
        set_ = std::move(next);
    }
    return true;
}

void UiRenderer::render(rhi::CommandList& commands, ImDrawData* draw_data, u32 target_width,
                        u32 target_height) {
    if (!valid() || draw_data == nullptr || device_ == nullptr) {
        return;
    }
    if (!ensure_target(target_width, target_height)) {
        return;
    }

    commands.transition(*ui_target_, rhi::TextureLayout::ColorAttachment);
    rhi::ClearColor transparent{0.0f, 0.0f, 0.0f, 0.0f};
    commands.begin_rendering(*ui_target_, nullptr, false, transparent, false);
    ImGui_ImplVulkan_RenderDrawData(draw_data,
                                    static_cast<VkCommandBuffer>(commands.native_handle()));
    commands.end_rendering();
    commands.transition(*ui_target_, rhi::TextureLayout::ShaderRead);

    // The composite fills the swapchain regardless of the UI target size; when the UI
    // target matches DisplaySize*FramebufferScale the sampling is 1:1.
    commands.transition(device_->backbuffer(), rhi::TextureLayout::ColorAttachment);
    commands.begin_backbuffer_rendering(true, {0.0f, 0.0f, 0.0f, 1.0f});
    commands.bind_pipeline(*pipeline_);
    commands.bind_descriptor_set(0, *set_);
    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(device_->width()),
                          static_cast<f32>(device_->height()));
    commands.set_scissor(0, 0, device_->width(), device_->height());
    commands.draw(3);
    commands.end_rendering();
    commands.transition(device_->backbuffer(), rhi::TextureLayout::Present);
}

rhi::Texture* UiRenderer::target() const {
    return ui_target_.get();
}

bool UiRenderer::valid() const {
    return device_ != nullptr && ui_target_ != nullptr && pipeline_ != nullptr && set_ != nullptr &&
           params_ != nullptr;
}

} // namespace whale::ui
