#include "whale/renderer/Taa.h"

#include "whale/core/Log.h"

#include <algorithm>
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

TaaPass::TaaPass() = default;
TaaPass::~TaaPass() = default;

bool TaaPass::create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                     const std::filesystem::path& resolve_shader) {
    device_ = &device;
    const std::vector<u8> vertex_code = read_binary_file(vertex_shader);
    const std::vector<u8> resolve_code = read_binary_file(resolve_shader);
    if (vertex_code.empty() || resolve_code.empty()) {
        WHALE_LOG_ERROR("taa", "failed to read TAA shaders");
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

    rhi::SamplerDesc color_desc;
    color_desc.linear = true;
    color_desc.repeat = false;
    color_desc.mip_linear = false;
    color_sampler_ = device.create_sampler(color_desc);

    rhi::SamplerDesc point_desc;
    point_desc.linear = false;
    point_desc.repeat = false;
    point_desc.mip_linear = false;
    point_sampler_ = device.create_sampler(point_desc);
    if (!layout_ || !color_sampler_ || !point_sampler_) {
        WHALE_LOG_ERROR("taa", "failed to create TAA layout/samplers");
        return false;
    }

    const rhi::DescriptorSetLayout* layouts[] = {layout_.get()};
    rhi::PipelineDesc desc;
    desc.vertex_spirv = vertex_code;
    desc.fragment_spirv = resolve_code;
    desc.descriptor_layouts = layouts;
    desc.vertex_stride = 0;
    desc.depth_test = false;
    desc.depth_write = false;
    desc.cull_back_faces = false;
    desc.use_swapchain_format = false;
    desc.color_format = rhi::TextureFormat::Rgba16Float;
    // Attachment 1 carries linear depth into the history for the opt-in disocclusion test.
    desc.color_format1 = rhi::TextureFormat::R32Float;
    desc.depth_attachment = false;
    desc.color_attachment_count = 2;
    pipeline_ = device.create_pipeline(desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("taa", "failed to create the TAA pipeline");
        return false;
    }

    // Neutral 1x1 normal for the forward path, where no normal target exists. The shader skips
    // normal rejection unless the host explicitly binds a real normal buffer.
    rhi::TextureDesc normal_desc;
    normal_desc.width = 1;
    normal_desc.height = 1;
    normal_desc.format = rhi::TextureFormat::Rgba16Float;
    normal_desc.usage = rhi::TextureUsage::Sampled;
    normal_desc.name = "taa_neutral_normal";
    dummy_normal_ = device.create_texture(normal_desc);
    if (!dummy_normal_) {
        WHALE_LOG_ERROR("taa", "failed to create the neutral normal texture");
        return false;
    }

    resize(device);
    return valid();
}

void TaaPass::destroy() {
    for (auto& set : sets_) {
        set.reset();
    }
    for (auto& buffer : params_buffers_) {
        buffer.reset();
    }
    dummy_normal_.reset();
    history_depth_.reset();
    history_.reset();
    pipeline_.reset();
    point_sampler_.reset();
    color_sampler_.reset();
    layout_.reset();
    device_ = nullptr;
}

void TaaPass::resize(rhi::Device& device) {
    if (device_ == nullptr) {
        device_ = &device;
    }
    width_ = std::max(1u, device.width());
    height_ = std::max(1u, device.height());

    rhi::TextureDesc desc;
    desc.width = width_;
    desc.height = height_;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferSrc |
                 rhi::TextureUsage::TransferDst;
    desc.name = "taa_history";
    history_ = device.create_texture(desc);

    rhi::TextureDesc depth_desc;
    depth_desc.width = width_;
    depth_desc.height = height_;
    depth_desc.format = rhi::TextureFormat::R32Float;
    depth_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferSrc |
                       rhi::TextureUsage::TransferDst;
    depth_desc.name = "taa_history_depth";
    history_depth_ = device.create_texture(depth_desc);

    pending_resets_ = 3;
    reset_pending_ = true;
}

bool TaaPass::valid() const {
    return pipeline_ != nullptr && layout_ != nullptr && history_ != nullptr &&
           history_depth_ != nullptr && dummy_normal_ != nullptr &&
           color_sampler_ != nullptr && point_sampler_ != nullptr;
}

TextureHandle TaaPass::add_to_graph(FrameGraph& graph, TextureHandle current, TextureHandle velocity,
                                    TextureHandle depth, const TaaSettings& settings) {
    return add_to_graph(graph, current, velocity, depth, FrameGraph::kInvalid, settings);
}

TextureHandle TaaPass::add_to_graph(FrameGraph& graph, TextureHandle current, TextureHandle velocity,
                                    TextureHandle depth, TextureHandle normals,
                                    const TaaSettings& settings) {
    if (!valid()) {
        return FrameGraph::kInvalid;
    }
    rhi::Texture* current_texture = graph.texture(current);
    rhi::Texture* velocity_texture = graph.texture(velocity);
    rhi::Texture* depth_texture = graph.texture(depth);
    rhi::Texture* normal_texture = normals != FrameGraph::kInvalid ? graph.texture(normals) : nullptr;
    const TextureHandle history_handle = graph.import_texture(*history_);
    const TextureHandle history_depth_handle = graph.import_texture(*history_depth_);
    if (current_texture == nullptr || velocity_texture == nullptr || depth_texture == nullptr) {
        WHALE_LOG_ERROR("taa", "invalid resolve inputs");
        return FrameGraph::kInvalid;
    }
    normals_bound_ = normal_texture != nullptr;
    const TextureHandle current_normal =
        normal_texture != nullptr ? normals : graph.import_texture(*dummy_normal_);

    rhi::TextureDesc output_desc;
    output_desc.width = width_;
    output_desc.height = height_;
    output_desc.format = rhi::TextureFormat::Rgba16Float;
    output_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                        rhi::TextureUsage::TransferSrc;
    output_desc.name = "taa_resolved";
    const TextureHandle output_handle = graph.create_texture(output_desc);
    if (output_handle == FrameGraph::kInvalid) {
        return FrameGraph::kInvalid;
    }

    rhi::TextureDesc depth_output_desc;
    depth_output_desc.width = width_;
    depth_output_desc.height = height_;
    depth_output_desc.format = rhi::TextureFormat::R32Float;
    depth_output_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                              rhi::TextureUsage::TransferSrc;
    depth_output_desc.name = "taa_resolved_depth";
    const TextureHandle depth_output_handle = graph.create_texture(depth_output_desc);
    if (depth_output_handle == FrameGraph::kInvalid) {
        return FrameGraph::kInvalid;
    }

    rhi::Texture* normal_input = graph.texture(current_normal);
    if (normal_input == nullptr) {
        return FrameGraph::kInvalid;
    }

    sharpen_ = settings.sharpen;
    settings_ = settings;

    // A debug view overwrites out_color, so copying it would put the mask into next frame's
    // history. Skip that copy while a mask is active and reset when it is turned off.
    const bool debug_active = settings.debug != 0;
    if (debug_mask_active_ && !debug_active) {
        reset_pending_ = true;
    }
    debug_mask_active_ = debug_active;

    for (u32 slot = 0; slot < kRing; ++slot) {
        params_buffers_[slot] = device_->create_buffer(nullptr, sizeof(Params), rhi::BufferUsage::Uniform);
        sets_[slot] = device_->create_descriptor_set(*layout_);
        if (!params_buffers_[slot] || !sets_[slot]) {
            return FrameGraph::kInvalid;
        }
        sets_[slot]->write_uniform_buffer(0, *params_buffers_[slot], sizeof(Params));
        sets_[slot]->write_combined_image_sampler(1, *current_texture, *color_sampler_);
        sets_[slot]->write_combined_image_sampler(2, *velocity_texture, *point_sampler_);
        sets_[slot]->write_combined_image_sampler(3, *depth_texture, *point_sampler_);
        sets_[slot]->write_combined_image_sampler(4, *history_, *color_sampler_);
        sets_[slot]->write_combined_image_sampler(5, *history_depth_, *color_sampler_);
        sets_[slot]->write_combined_image_sampler(6, *normal_input, *point_sampler_);
    }

    FrameGraph::RasterTargets resolve_targets;
    resolve_targets.color = output_handle;
    resolve_targets.color1 = depth_output_handle;
    resolve_targets.load_color = false;
    resolve_targets.clear = {0.0f, 0.0f, 0.0f, 1.0f};
    graph.add_raster_pass("taa.resolve", resolve_targets,
                          [this](rhi::CommandList& commands) {
                              record_resolve(commands, device_->frame_index());
                          });
    graph.add_read("taa.resolve", current);
    graph.add_read("taa.resolve", velocity);
    graph.add_read("taa.resolve", depth);
    graph.add_read("taa.resolve", history_handle);
    graph.add_read("taa.resolve", history_depth_handle);
    graph.add_read("taa.resolve", current_normal);

    if (!debug_active) {
        graph.add_copy_pass("taa.history", output_handle, history_handle);
        graph.add_side_effect(history_handle);
    }
    graph.add_copy_pass("taa.history_depth", depth_output_handle, history_depth_handle);
    graph.add_side_effect(history_depth_handle);

    if (reset_pending_) {
        pending_resets_ = 3;
        reset_pending_ = false;
    }
    return output_handle;
}

void TaaPass::record_resolve(rhi::CommandList& commands, u64 frame_index) {
    const u32 slot = static_cast<u32>(frame_index % kRing);
    if (!params_buffers_[slot] || !sets_[slot]) {
        return;
    }
    Params params;
    params.resolution_x = static_cast<f32>(width_);
    params.resolution_y = static_cast<f32>(height_);
    params.sharpen = sharpen_;
    params.reset = pending_resets_ > 0 ? 1.0f : 0.0f;
    params.clamp_radius = static_cast<f32>(settings_.clamp_radius);
    params.clamp_gamma = settings_.clamp_gamma;
    params.clamp_mode = static_cast<f32>(settings_.clamp_mode);
    params.max_velocity = settings_.max_velocity_screen;
    params.depth_edge_threshold = settings_.depth_edge_threshold;
    params.spatial_fallback = settings_.spatial_fallback ? 1.0f : 0.0f;
    params.use_normals = ((settings_.normal_rejection || settings_.cop) && normals_bound_) ? 1.0f
                                                                                          : 0.0f;
    params.debug = static_cast<f32>(settings_.debug);
    params.near_plane = near_plane_;
    params.far_plane = far_plane_;
    params.use_depth_history = settings_.depth_rejection ? 1.0f : 0.0f;
    params.validate_velocity = settings_.velocity_validation ? 1.0f : 0.0f;
    params.cop = settings_.cop ? 1.0f : 0.0f;
    params.cop_radius = static_cast<f32>(std::clamp(settings_.cop_radius, 1u, 2u));
    params.cop_normal_threshold = settings_.cop_normal_threshold;
    params.cop_velocity_tolerance = settings_.cop_velocity_tolerance;
    params_buffers_[slot]->write(&params, sizeof(params));
    if (pending_resets_ > 0) {
        --pending_resets_;
    }

    commands.bind_pipeline(*pipeline_);
    commands.bind_descriptor_set(0, *sets_[slot]);
    commands.set_viewport(0.0f, 0.0f, static_cast<f32>(width_), static_cast<f32>(height_));
    commands.set_scissor(0, 0, width_, height_);
    commands.draw(3);
}

} // namespace whale::renderer
