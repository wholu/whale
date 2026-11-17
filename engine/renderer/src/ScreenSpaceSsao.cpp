// ScreenSpaceSsao.cpp - The SSAO pass.
//
// Split out of engine/renderer/src/ScreenSpace.cpp by the module-layout split lane.
// The definitions moved verbatim; the shared helpers now live in
// ScreenSpaceSupport.h.

#include "whale/renderer/ScreenSpace.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <limits>
#include <span>
#include <vector>


#include "ScreenSpaceSupport.h"

namespace whale::renderer {

SsaoPass::SsaoPass() = default;
SsaoPass::~SsaoPass() = default;

bool SsaoPass::create(rhi::Device& device, const std::filesystem::path& ssao_shader,
                      const std::filesystem::path& blur_shader) {
    destroy();
    device_ = &device;
    if (!capabilities_allow_screen_space(device)) {
        return false;
    }

    const std::vector<u8> ssao_code = read_binary_file(ssao_shader);
    const std::vector<u8> blur_code = read_binary_file(blur_shader);
    if (ssao_code.empty() || blur_code.empty()) {
        WHALE_LOG_ERROR("ssao", "failed to read SSAO shaders ('{}', '{}')", ssao_shader.string(),
                      blur_shader.string());
        return false;
    }

    static const rhi::DescriptorBinding ssao_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding blur_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
    };
    ssao_layout_ = device.create_descriptor_set_layout(ssao_bindings);
    blur_layout_ = device.create_descriptor_set_layout(blur_bindings);

    rhi::SamplerDesc point_desc;
    point_desc.linear = false;
    point_desc.repeat = false;
    point_desc.mip_linear = false;
    point_sampler_ = device.create_sampler(point_desc);

    rhi::SamplerDesc linear_desc;
    linear_desc.linear = true;
    linear_desc.repeat = false;
    linear_desc.mip_linear = false;
    linear_sampler_ = device.create_sampler(linear_desc);

    if (!ssao_layout_ || !blur_layout_ || !point_sampler_ || !linear_sampler_) {
        WHALE_LOG_ERROR("ssao", "failed to create SSAO layouts/samplers");
        return false;
    }

    const rhi::DescriptorSetLayout* ssao_layouts[] = {ssao_layout_.get()};
    rhi::ComputePipelineDesc ssao_desc;
    ssao_desc.spirv = ssao_code;
    ssao_desc.descriptor_layouts = ssao_layouts;
    ssao_desc.name = "ssao";
    ssao_pipeline_ = device.create_compute_pipeline(ssao_desc);

    const rhi::DescriptorSetLayout* blur_layouts[] = {blur_layout_.get()};
    rhi::ComputePipelineDesc blur_desc;
    blur_desc.spirv = blur_code;
    blur_desc.descriptor_layouts = blur_layouts;
    blur_desc.name = "ssao-blur";
    blur_pipeline_ = device.create_compute_pipeline(blur_desc);
    if (!ssao_pipeline_ || !blur_pipeline_) {
        WHALE_LOG_ERROR("ssao", "failed to create SSAO compute pipelines");
        return false;
    }

    const std::vector<u8> noise = generate_blue_noise(kBlueNoiseSize);
    std::vector<u8> rgba(static_cast<usize>(kBlueNoiseSize) * kBlueNoiseSize * 4u, 255);
    for (usize index = 0; index < noise.size(); ++index) {
        rgba[index * 4u] = noise[index];
    }
    rhi::TextureDesc noise_desc;
    noise_desc.width = kBlueNoiseSize;
    noise_desc.height = kBlueNoiseSize;
    noise_desc.format = rhi::TextureFormat::Rgba8Unorm;
    noise_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    noise_desc.name = "ssao_blue_noise";
    blue_noise_ = device.create_texture(noise_desc);
    if (!blue_noise_ || !device.upload_texture(*blue_noise_, rgba.data(), rgba.size())) {
        WHALE_LOG_ERROR("ssao", "failed to create the blue-noise texture");
        return false;
    }

    return valid();
}

void SsaoPass::destroy() {
    for (auto& set : ssao_sets_) {
        set.reset();
    }
    for (auto& buffer : ssao_params_) {
        buffer.reset();
    }
    for (auto& set : blur_sets_) {
        set.reset();
    }
    for (auto& buffer : blur_params_) {
        buffer.reset();
    }
    blue_noise_.reset();
    blur_pipeline_.reset();
    ssao_pipeline_.reset();
    linear_sampler_.reset();
    point_sampler_.reset();
    blur_layout_.reset();
    ssao_layout_.reset();
    device_ = nullptr;
}

bool SsaoPass::valid() const {
    return device_ != nullptr && ssao_pipeline_ != nullptr && blur_pipeline_ != nullptr &&
           ssao_layout_ != nullptr && blur_layout_ != nullptr && blue_noise_ != nullptr &&
           point_sampler_ != nullptr;
}

TextureHandle SsaoPass::add_to_graph(FrameGraph& graph, const SsaoInputs& inputs,
                                     const ScreenSpaceView& view, const SsaoSettings& settings) {
    if (!valid() || !settings.enabled) {
        return FrameGraph::kInvalid;
    }
    rhi::Texture* depth_texture = graph.texture(inputs.depth);
    if (depth_texture == nullptr) {
        WHALE_LOG_ERROR("ssao", "SSAO requires a depth texture");
        return FrameGraph::kInvalid;
    }
    rhi::Texture* normal_texture = graph.texture(inputs.normals);

    width_ = depth_texture->width();
    height_ = depth_texture->height();
    view_ = view;
    view_.width = width_;
    view_.height = height_;
    settings_ = settings;
    has_normals_ = normal_texture != nullptr;
    normals_encoded_ = inputs.normals_encoded;

    const u32 half_width = half_extent(width_);
    const u32 half_height = half_extent(height_);

    rhi::TextureDesc raw_desc;
    raw_desc.width = half_width;
    raw_desc.height = half_height;
    raw_desc.format = rhi::TextureFormat::Rgba8Unorm;
    raw_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                     rhi::TextureUsage::TransferSrc;
    raw_desc.name = "ssao_raw";
    const TextureHandle raw = graph.create_texture(raw_desc);

    rhi::TextureDesc blur_desc;
    blur_desc.width = half_width;
    blur_desc.height = half_height;
    blur_desc.format = rhi::TextureFormat::Rgba8Unorm;
    blur_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                      rhi::TextureUsage::TransferSrc;
    blur_desc.name = "ssao_ao";
    const TextureHandle blurred = graph.create_texture(blur_desc);
    if (raw == FrameGraph::kInvalid || blurred == FrameGraph::kInvalid) {
        WHALE_LOG_ERROR("ssao", "failed to allocate the SSAO targets");
        return FrameGraph::kInvalid;
    }
    rhi::Texture* raw_texture = graph.texture(raw);
    rhi::Texture* blurred_texture = graph.texture(blurred);
    if (raw_texture == nullptr || blurred_texture == nullptr) {
        return FrameGraph::kInvalid;
    }

    for (u32 slot = 0; slot < kRing; ++slot) {
        ssao_params_[slot] = device_->create_buffer(nullptr, sizeof(SsaoParamsBlock), rhi::BufferUsage::Uniform);
        ssao_sets_[slot] = device_->create_descriptor_set(*ssao_layout_);
        blur_params_[slot] = device_->create_buffer(nullptr, sizeof(SsaoBlurParamsBlock), rhi::BufferUsage::Uniform);
        blur_sets_[slot] = device_->create_descriptor_set(*blur_layout_);
        if (!ssao_params_[slot] || !ssao_sets_[slot] || !blur_params_[slot] || !blur_sets_[slot]) {
            WHALE_LOG_ERROR("ssao", "failed to allocate SSAO parameters");
            return FrameGraph::kInvalid;
        }
        ssao_sets_[slot]->write_uniform_buffer(0, *ssao_params_[slot], sizeof(SsaoParamsBlock));
        ssao_sets_[slot]->write_combined_image_sampler(1, *depth_texture, *point_sampler_);
        ssao_sets_[slot]->write_combined_image_sampler(2, normal_texture != nullptr ? *normal_texture
                                                                                    : *depth_texture,
                                                       *point_sampler_);
        ssao_sets_[slot]->write_combined_image_sampler(3, *blue_noise_, *point_sampler_);
        ssao_sets_[slot]->write_storage_image(4, *raw_texture);

        blur_sets_[slot]->write_uniform_buffer(0, *blur_params_[slot], sizeof(SsaoBlurParamsBlock));
        blur_sets_[slot]->write_combined_image_sampler(1, *raw_texture, *point_sampler_);
        blur_sets_[slot]->write_combined_image_sampler(2, *depth_texture, *point_sampler_);
        blur_sets_[slot]->write_combined_image_sampler(3, normal_texture != nullptr ? *normal_texture
                                                                                    : *depth_texture,
                                                       *point_sampler_);
        blur_sets_[slot]->write_storage_image(4, *blurred_texture);
        // The parameter blocks are written every frame by record_ssao()/record_blur().
    }

    std::vector<TextureHandle> reads;
    reads.push_back(inputs.depth);
    if (inputs.normals != FrameGraph::kInvalid) {
        reads.push_back(inputs.normals);
    }
    const TextureHandle raw_write[] = {raw};
    graph.add_compute_pass(
        "ssao.raw", reads, raw_write,
        [this](rhi::CommandList& commands) { record_ssao(commands, device_->frame_index()); });

    std::vector<TextureHandle> blur_reads;
    blur_reads.push_back(raw);
    blur_reads.push_back(inputs.depth);
    if (inputs.normals != FrameGraph::kInvalid) {
        blur_reads.push_back(inputs.normals);
    }
    const TextureHandle blur_write[] = {blurred};
    graph.add_compute_pass(
        "ssao.blur", blur_reads, blur_write,
        [this](rhi::CommandList& commands) { record_blur(commands, device_->frame_index()); });

    return blurred;
}


void SsaoPass::record_ssao(rhi::CommandList& commands, u64 frame_index) {
    const u32 slot = static_cast<u32>(frame_index % kRing);
    if (!ssao_pipeline_ || !ssao_sets_[slot] || !ssao_params_[slot]) {
        return;
    }

    SsaoParamsBlock params{};
    params.projection = view_.projection;
    params.inverse_projection = view_.inverse_projection();
    params.view = view_.view;
    params.viewport = Vec4(static_cast<f32>(width_), static_cast<f32>(height_),
                           static_cast<f32>(half_extent(width_)), static_cast<f32>(half_extent(height_)));
    params.params0 = Vec4(settings_.radius, settings_.intensity, settings_.bias, settings_.thickness);
    params.params1 = Vec4(settings_.power, view_.near_plane, view_.far_plane, 0.0f);
    params.params2 = Vec4(has_normals_ ? 1.0f : 0.0f, normals_encoded_ ? 1.0f : 0.0f, 0.0f, 0.0f);
    const std::array<Vec3, kSsaoSampleCount> kernel = ssao_sample_kernel();
    for (u32 index = 0; index < kSsaoSampleCount; ++index) {
        params.kernel[index] = Vec4(kernel[index], 0.0f);
    }
    (void)ssao_params_[slot]->write(&params, sizeof(params));

    commands.bind_compute_pipeline(*ssao_pipeline_);
    commands.bind_compute_descriptor_set(0, *ssao_sets_[slot]);
    commands.dispatch(group_count(half_extent(width_)), group_count(half_extent(height_)));
}

void SsaoPass::record_blur(rhi::CommandList& commands, u64 frame_index) {
    const u32 slot = static_cast<u32>(frame_index % kRing);
    if (!blur_pipeline_ || !blur_sets_[slot] || !blur_params_[slot]) {
        return;
    }

    SsaoBlurParamsBlock params{};
    params.viewport = Vec4(static_cast<f32>(width_), static_cast<f32>(height_),
                           static_cast<f32>(half_extent(width_)), static_cast<f32>(half_extent(height_)));
    params.params0 = Vec4(settings_.blur_depth_sigma, settings_.blur_normal_power, view_.near_plane,
                          view_.far_plane);
    params.params1 = Vec4(has_normals_ ? 1.0f : 0.0f, normals_encoded_ ? 1.0f : 0.0f, 0.0f, 0.0f);
    (void)blur_params_[slot]->write(&params, sizeof(params));

    commands.bind_compute_pipeline(*blur_pipeline_);
    commands.bind_compute_descriptor_set(0, *blur_sets_[slot]);
    commands.dispatch(group_count(half_extent(width_)), group_count(half_extent(height_)));
}

} // namespace whale::renderer
