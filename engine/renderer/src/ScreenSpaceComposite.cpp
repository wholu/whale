// ScreenSpaceComposite.cpp - The composite pass.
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

ScreenSpaceComposite::ScreenSpaceComposite() = default;
ScreenSpaceComposite::~ScreenSpaceComposite() = default;

bool ScreenSpaceComposite::create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                                  const std::filesystem::path& fragment_shader) {
    destroy();
    device_ = &device;
    const std::vector<u8> vertex_code = read_binary_file(vertex_shader);
    const std::vector<u8> fragment_code = read_binary_file(fragment_shader);
    if (vertex_code.empty() || fragment_code.empty()) {
        WHALE_LOG_ERROR("screenspace", "failed to read the screen-space composite shaders");
        return false;
    }

    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {6, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    layout_ = device.create_descriptor_set_layout(bindings);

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

    if (!layout_ || !point_sampler_ || !linear_sampler_) {
        WHALE_LOG_ERROR("screenspace", "failed to create the screen-space composite layout");
        return false;
    }

    const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
    rhi::PipelineDesc desc;
    desc.vertex_spirv = vertex_code;
    desc.fragment_spirv = fragment_code;
    desc.descriptor_layouts = layouts;
    desc.vertex_stride = 0;
    desc.depth_test = false;
    desc.depth_write = false;
    desc.cull_back_faces = false;
    desc.use_swapchain_format = false;
    desc.color_format = rhi::TextureFormat::Rgba16Float;
    desc.depth_attachment = false;
    desc.color_attachment_count = 1;
    pipeline_ = device.create_pipeline(desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("screenspace", "failed to create the screen-space composite pipeline");
        return false;
    }

    rhi::TextureDesc white_desc;
    white_desc.width = 1;
    white_desc.height = 1;
    white_desc.format = rhi::TextureFormat::Rgba8Unorm;
    white_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    white_desc.name = "screenspace_white";
    white_ao_ = device.create_texture(white_desc);
    const u8 white[4] = {255, 255, 255, 255};
    if (!white_ao_ || !device.upload_texture(*white_ao_, white, sizeof(white))) {
        WHALE_LOG_ERROR("screenspace", "failed to create the white AO placeholder");
        return false;
    }

    rhi::TextureDesc empty_desc;
    empty_desc.width = 1;
    empty_desc.height = 1;
    empty_desc.format = rhi::TextureFormat::Rgba8Unorm;
    empty_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    empty_desc.name = "screenspace_empty_reflection";
    empty_reflection_ = device.create_texture(empty_desc);
    const u8 empty[4] = {0, 0, 0, 0};
    if (!empty_reflection_ || !device.upload_texture(*empty_reflection_, empty, sizeof(empty))) {
        WHALE_LOG_ERROR("screenspace", "failed to create the empty reflection placeholder");
        return false;
    }

    return valid();
}

void ScreenSpaceComposite::destroy() {
    for (auto& set : sets_) {
        set.reset();
    }
    for (auto& buffer : params_) {
        buffer.reset();
    }
    empty_reflection_.reset();
    white_ao_.reset();
    linear_sampler_.reset();
    point_sampler_.reset();
    pipeline_.reset();
    layout_.reset();
    device_ = nullptr;
}

bool ScreenSpaceComposite::valid() const {
    return device_ != nullptr && pipeline_ != nullptr && layout_ != nullptr &&
           point_sampler_ != nullptr && linear_sampler_ != nullptr && white_ao_ != nullptr &&
           empty_reflection_ != nullptr;
}

TextureHandle ScreenSpaceComposite::add_to_graph(FrameGraph& graph,
                                                 const ScreenSpaceCompositeInputs& inputs,
                                                 const ScreenSpaceView& view,
                                                 const ScreenSpaceCompositeSettings& settings) {
    if (!valid()) {
        return FrameGraph::kInvalid;
    }
    has_ao_ = settings.ao_enabled && inputs.ao != FrameGraph::kInvalid;
    has_reflection_ = settings.reflection_enabled && inputs.reflection != FrameGraph::kInvalid;
    if (!has_ao_ && !has_reflection_) {
        return FrameGraph::kInvalid;
    }
    rhi::Texture* scene_texture = graph.texture(inputs.scene_color);
    if (scene_texture == nullptr) {
        WHALE_LOG_ERROR("screenspace", "composite requires the lit scene color");
        return FrameGraph::kInvalid;
    }
    rhi::Texture* depth_texture = graph.texture(inputs.depth);
    rhi::Texture* ao_texture = has_ao_ ? graph.texture(inputs.ao) : nullptr;
    rhi::Texture* reflection_texture = has_reflection_ ? graph.texture(inputs.reflection) : nullptr;
    rhi::Texture* normal_texture = graph.texture(inputs.normals);
    rhi::Texture* material_texture = graph.texture(inputs.material);
    has_normals_ = normal_texture != nullptr;
    has_material_ = inputs.material_has_roughness && material_texture != nullptr;

    width_ = scene_texture->width();
    height_ = scene_texture->height();
    view_ = view;
    view_.width = width_;
    view_.height = height_;
    ao_strength_ = settings.ao_strength;
    reflection_strength_ = settings.reflection_strength;
    max_roughness_ = settings.max_roughness;
    material_roughness_ = settings.material_roughness;
    reflection_f0_ = settings.reflection_f0;

    rhi::TextureDesc desc;
    desc.width = width_;
    desc.height = height_;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                 rhi::TextureUsage::TransferSrc;
    desc.name = "screen_space_hdr";
    const TextureHandle output = graph.create_texture(desc);
    if (output == FrameGraph::kInvalid) {
        WHALE_LOG_ERROR("screenspace", "failed to allocate the composite target");
        return FrameGraph::kInvalid;
    }

    for (u32 slot = 0; slot < kRing; ++slot) {
        params_[slot] = device_->create_buffer(nullptr, sizeof(CompositeParamsBlock), rhi::BufferUsage::Uniform);
        sets_[slot] = device_->create_descriptor_set(*layout_);
        if (!params_[slot] || !sets_[slot]) {
            WHALE_LOG_ERROR("screenspace", "failed to allocate composite parameters");
            return FrameGraph::kInvalid;
        }
        sets_[slot]->write_uniform_buffer(0, *params_[slot], sizeof(CompositeParamsBlock));
        sets_[slot]->write_combined_image_sampler(1, *scene_texture, *linear_sampler_);
        sets_[slot]->write_combined_image_sampler(
            2, ao_texture != nullptr ? *ao_texture : *white_ao_, *linear_sampler_);
        sets_[slot]->write_combined_image_sampler(
            3, reflection_texture != nullptr ? *reflection_texture : *empty_reflection_, *linear_sampler_);
        sets_[slot]->write_combined_image_sampler(
            4, depth_texture != nullptr ? *depth_texture : *white_ao_, *point_sampler_);
        sets_[slot]->write_combined_image_sampler(
            5, normal_texture != nullptr ? *normal_texture : *white_ao_, *point_sampler_);
        sets_[slot]->write_combined_image_sampler(
            6, material_texture != nullptr ? *material_texture : *white_ao_, *point_sampler_);
    }

    FrameGraph::RasterTargets targets;
    targets.color = output;
    targets.load_color = false;
    targets.clear = {0.0f, 0.0f, 0.0f, 1.0f};
    graph.add_raster_pass("screen.composite", targets,
                          [this](rhi::CommandList& commands) {
                              record(commands, device_->frame_index());
                          });
    graph.add_read("screen.composite", inputs.scene_color);
    if (has_ao_) {
        graph.add_read("screen.composite", inputs.ao);
    }
    if (has_reflection_) {
        graph.add_read("screen.composite", inputs.reflection);
    }
    if (depth_texture != nullptr) {
        graph.add_read("screen.composite", inputs.depth);
    }
    if (has_normals_) {
        graph.add_read("screen.composite", inputs.normals);
    }
    if (has_material_) {
        graph.add_read("screen.composite", inputs.material);
    }

    return output;
}


void ScreenSpaceComposite::record(rhi::CommandList& commands, u64 frame_index) {
    const u32 slot = static_cast<u32>(frame_index % kRing);
    if (!pipeline_ || !sets_[slot] || !params_[slot]) {
        return;
    }

    CompositeParamsBlock block{};
    block.view = view_.view;
    block.inverse_projection = view_.inverse_projection();
    block.viewport = Vec4(static_cast<f32>(width_), static_cast<f32>(height_),
                          static_cast<f32>(half_extent(width_)), static_cast<f32>(half_extent(height_)));
    block.params0 = Vec4(ao_strength_, reflection_strength_, max_roughness_, material_roughness_);
    block.params1 = Vec4(reflection_f0_, has_ao_ ? 1.0f : 0.0f, has_reflection_ ? 1.0f : 0.0f,
                         has_normals_ ? 1.0f : 0.0f);
    block.params2 = Vec4(has_material_ ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
    (void)params_[slot]->write(&block, sizeof(block));

    commands.bind_pipeline(*pipeline_);
    commands.bind_descriptor_set(0, *sets_[slot]);
    commands.set_viewport(0.0f, static_cast<f32>(height_), static_cast<f32>(width_),
                          -static_cast<f32>(height_));
    commands.set_scissor(0, 0, width_, height_);
    commands.draw(3);
}

} // namespace whale::renderer
