#include "whale/renderer/Tonemap.h"

#include "whale/core/Log.h"

#include <fstream>
#include <span>
#include <vector>

namespace whale::renderer {
namespace {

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
    std::vector<u8> data(static_cast<usize>(size));
    if (!file.read(reinterpret_cast<char*>(data.data()), size)) {
        return {};
    }
    return data;
}

} // namespace

TonemapPass::TonemapPass() = default;
TonemapPass::~TonemapPass() = default;

bool TonemapPass::create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                         const std::filesystem::path& fragment_shader, rhi::TextureFormat color_format,
                         bool use_swapchain_format) {
    device_ = &device;

    const std::vector<u8> vertex_code = read_binary_file(vertex_shader);
    const std::vector<u8> fragment_code = read_binary_file(fragment_shader);
    if (vertex_code.empty() || fragment_code.empty()) {
        WHALE_LOG_ERROR("tonemap", "failed to read shaders '{}' / '{}'", vertex_shader.string(),
                        fragment_shader.string());
        return false;
    }

    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    layout_ = device.create_descriptor_set_layout(bindings);
    params_buffer_ = device.create_buffer(nullptr, sizeof(TonemapParams), rhi::BufferUsage::Uniform);
    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(sampler_desc);
    rhi::TextureDesc black_desc;
    black_desc.width = 1;
    black_desc.height = 1;
    black_desc.format = rhi::TextureFormat::Rgba8Unorm;
    black_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    black_desc.name = "tonemap.black-local-fog";
    black_fallback_ = device.create_texture(black_desc);
    const u32 black_pixel = 0u;
    if (black_fallback_) {
        (void)device.upload_texture(*black_fallback_, &black_pixel, sizeof(black_pixel));
    }
    local_fog_ = black_fallback_.get();

    if (!layout_ || !params_buffer_ || !sampler_ || !black_fallback_) {
        WHALE_LOG_ERROR("tonemap", "failed to create tonemap resources");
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
    pipeline_desc.use_swapchain_format = use_swapchain_format;
    pipeline_desc.color_format = color_format;
    // The swapchain pass always carries the depth buffer; offscreen targets (the editor
    // viewport) do not, so their pipelines must omit the depth attachment.
    pipeline_desc.depth_attachment = use_swapchain_format;
    pipeline_ = device.create_pipeline(pipeline_desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("tonemap", "failed to create the tonemap pipeline");
        return false;
    }
    return true;
}

bool TonemapPass::set_source(rhi::Device& device, rhi::Texture& source) {
    if (!layout_ || !sampler_ || pipeline_ == nullptr) {
        return false;
    }
    // Fallbacks: 1x1 black bloom and a neutral 1x1 exposure are created by the caller in M7.
    return set_sources(device, source, source, source);
}

bool TonemapPass::set_sources(rhi::Device& device, rhi::Texture& source, rhi::Texture& exposure,
                              rhi::Texture& bloom) {
    if (!layout_ || !sampler_ || pipeline_ == nullptr) {
        return false;
    }
    auto set = device.create_descriptor_set(*layout_);
    if (!set) {
        return false;
    }
    set->write_uniform_buffer(0, *params_buffer_, sizeof(TonemapParams));
    set->write_combined_image_sampler(1, source, *sampler_);
    set->write_combined_image_sampler(2, exposure, *sampler_);
    set->write_combined_image_sampler(3, bloom, *sampler_);
    set->write_combined_image_sampler(4, local_fog_ != nullptr ? *local_fog_ : *black_fallback_, *sampler_);
    source_ = &source;
    exposure_ = &exposure;
    bloom_ = &bloom;
    set_ = std::move(set);
    return true;
}

bool TonemapPass::set_local_fog_source(rhi::Device& device, rhi::Texture& local_fog) {
    if (source_ == nullptr || exposure_ == nullptr || bloom_ == nullptr || !sampler_) {
        return false;
    }
    local_fog_ = &local_fog;
    return set_sources(device, *source_, *exposure_, *bloom_);
}

void TonemapPass::record(rhi::CommandList& commands, const TonemapParams& params, u32 width, u32 height) {
    if (!valid()) {
        return;
    }
    params_buffer_->write(&params, sizeof(params));
    const u32 target_width = width != 0 ? width : device_->width();
    const u32 target_height = height != 0 ? height : device_->height();
    commands.bind_pipeline(*pipeline_);
    commands.bind_descriptor_set(0, *set_);
    // The scene is rendered with a negative-height viewport (Y-up projection), so the
    // tonemap output is flipped relative to the swapchain. Flip it back when composing
    // the final image. UI is composited separately with its own UV flip.
    commands.set_viewport(0.0f, static_cast<f32>(target_height), static_cast<f32>(target_width),
                          -static_cast<f32>(target_height));
    commands.set_scissor(0, 0, target_width, target_height);
    commands.draw(3);
}

bool TonemapPass::valid() const {
    return params_buffer_ != nullptr && set_ != nullptr && pipeline_ != nullptr;
}

} // namespace whale::renderer
