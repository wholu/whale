#include "whale/renderer/Outline.h"

#include "whale/core/Log.h"
#include "whale/renderer/Mesh.h"

#include <algorithm>
#include <cstddef>
#include <fstream>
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

OutlinePass::OutlinePass() = default;
OutlinePass::~OutlinePass() = default;

bool OutlinePass::create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                         const std::filesystem::path& fragment_shader) {
    device_ = &device;
    const std::vector<u8> vertex_code = read_binary_file(vertex_shader);
    const std::vector<u8> fragment_code = read_binary_file(fragment_shader);
    if (vertex_code.empty() || fragment_code.empty()) {
        WHALE_LOG_ERROR("outline", "failed to read outline shaders");
        return false;
    }

    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    layout_ = device.create_descriptor_set_layout(bindings);

    rhi::SamplerDesc depth_desc;
    depth_desc.linear = false;
    depth_desc.repeat = false;
    depth_desc.mip_linear = false;
    depth_sampler_ = device.create_sampler(depth_desc);

    rhi::SamplerDesc mask_desc;
    mask_desc.linear = false;
    mask_desc.repeat = false;
    mask_desc.mip_linear = false;
    mask_sampler_ = device.create_sampler(mask_desc);

    // A 1x1 empty mask keeps the descriptor set complete for depth-only profiles.
    rhi::TextureDesc mask_tex_desc;
    mask_tex_desc.width = 1;
    mask_tex_desc.height = 1;
    mask_tex_desc.format = rhi::TextureFormat::Rgba8Unorm;
    mask_tex_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    mask_tex_desc.name = "outline_empty_mask";
    empty_mask_ = device.create_texture(mask_tex_desc);
    const u8 zero_mask[4] = {0u, 0u, 0u, 0u};
    if (empty_mask_ != nullptr) {
        device.upload_texture(*empty_mask_, zero_mask, sizeof(zero_mask));
    }
    if (!layout_ || !depth_sampler_ || !mask_sampler_ || !empty_mask_) {
        WHALE_LOG_ERROR("outline", "failed to create outline layout/sampler/mask");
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
    desc.color_attachment_count = 2;
    desc.color_format1 = rhi::TextureFormat::Rg16Float;
    pipeline_ = device.create_pipeline(desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("outline", "failed to create the outline pipeline");
        return false;
    }
    return true;
}

void OutlinePass::destroy() {
    for (auto& set : sets_) {
        set.reset();
    }
    for (auto& buffer : params_buffers_) {
        buffer.reset();
    }
    pipeline_.reset();
    empty_mask_.reset();
    mask_sampler_.reset();
    depth_sampler_.reset();
    layout_.reset();
    device_ = nullptr;
}

bool OutlinePass::valid() const {
    return device_ != nullptr && layout_ != nullptr && depth_sampler_ != nullptr &&
           mask_sampler_ != nullptr && empty_mask_ != nullptr && pipeline_ != nullptr;
}

void OutlinePass::add_to_graph(FrameGraph& graph, TextureHandle color, TextureHandle velocity,
                               TextureHandle depth, TextureHandle mask,
                               const OutlineSettings& settings, const bool* enabled, u32 width,
                               u32 height) {
    if (!valid()) {
        return;
    }
    rhi::Texture* depth_texture = graph.texture(depth);
    if (depth_texture == nullptr || graph.texture(color) == nullptr || graph.texture(velocity) == nullptr) {
        WHALE_LOG_ERROR("outline", "invalid outline inputs");
        return;
    }
    rhi::Texture* mask_texture = mask != FrameGraph::kInvalid ? graph.texture(mask) : nullptr;
    const bool uses_mask = settings.mode == OutlineMode::Stencil || settings.mode == OutlineMode::Both;
    if (uses_mask && mask_texture == nullptr) {
        WHALE_LOG_WARN("outline", "outline_mode requests a mask but none was supplied; using depth");
    }
    if (mask_texture == nullptr) {
        mask_texture = empty_mask_.get();
    }

    for (u32 slot = 0; slot < kRing; ++slot) {
        params_buffers_[slot] = device_->create_buffer(nullptr, sizeof(Params), rhi::BufferUsage::Uniform);
        sets_[slot] = device_->create_descriptor_set(*layout_);
        if (!params_buffers_[slot] || !sets_[slot]) {
            return;
        }
        sets_[slot]->write_uniform_buffer(0, *params_buffers_[slot], sizeof(Params));
        sets_[slot]->write_combined_image_sampler(1, *depth_texture, *depth_sampler_);
        sets_[slot]->write_combined_image_sampler(2, *mask_texture, *mask_sampler_);
    }

    FrameGraph::RasterTargets targets;
    targets.color = color;
    targets.color1 = velocity;
    targets.load_color = true;
    const u32 target_width = width != 0 ? width : device_->width();
    const u32 target_height = height != 0 ? height : device_->height();
    graph.add_raster_pass("toon.outline", targets,
                          [this, settings, enabled, target_width, target_height](
                              rhi::CommandList& commands) {
                              if (!settings.enabled || (enabled != nullptr && !*enabled)) {
                                  return;
                              }
                              record(commands, settings, target_width, target_height);
                          });
    graph.add_read("toon.outline", depth);
    if (mask != FrameGraph::kInvalid && mask_texture != empty_mask_.get()) {
        graph.add_read("toon.outline", mask);
    }
}

void OutlinePass::record(rhi::CommandList& commands, const OutlineSettings& settings, u32 width,
                         u32 height) {
    const u32 slot = static_cast<u32>(device_->frame_index() % kRing);
    Params params;
    params.color = Vec4(settings.color, 1.0f);
    params.params = {std::max(settings.width, 0.5f), std::max(settings.threshold, 1.0e-5f),
                     std::max(settings.near_plane, 1.0e-4f), std::max(settings.far_plane, 1.0e-3f)};
    params.edge = {std::max(settings.normal_threshold, 0.0f),
                   static_cast<f32>(settings.mode),
                   std::max(settings.tan_half_fov_y, 1.0e-4f),
                   std::max(settings.aspect, 1.0e-4f)};
    if (!params_buffers_[slot]->write(&params, sizeof(params)) || !sets_[slot]) {
        return;
    }
    commands.set_viewport(0.0f, static_cast<f32>(height), static_cast<f32>(width),
                          -static_cast<f32>(height));
    commands.set_scissor(0, 0, width, height);
    commands.bind_pipeline(*pipeline_);
    commands.bind_descriptor_set(0, *sets_[slot]);
    commands.draw(3);
}

OutlineMaskPass::OutlineMaskPass() = default;
OutlineMaskPass::~OutlineMaskPass() = default;

bool OutlineMaskPass::create(rhi::Device& device, const std::filesystem::path& static_vertex_shader,
                             const std::filesystem::path& skinned_vertex_shader,
                             const std::filesystem::path& skin_cache_vertex_shader,
                             const std::filesystem::path& fragment_shader,
                             const rhi::DescriptorSetLayout& camera_layout,
                             const rhi::DescriptorSetLayout& material_layout,
                             const rhi::DescriptorSetLayout* skin_cache_layout) {
    device_ = &device;
    const std::vector<u8> static_vertex = read_binary_file(static_vertex_shader);
    const std::vector<u8> skinned_vertex = read_binary_file(skinned_vertex_shader);
    const std::vector<u8> skin_cache_vertex =
        skin_cache_vertex_shader.empty() ? std::vector<u8>{} : read_binary_file(skin_cache_vertex_shader);
    const std::vector<u8> fragment = read_binary_file(fragment_shader);
    if (static_vertex.empty() || skinned_vertex.empty() || fragment.empty()) {
        WHALE_LOG_ERROR("outline", "failed to read outline mask shaders");
        return false;
    }

    static const rhi::VertexAttribute static_attributes[] = {
        {0, static_cast<u32>(offsetof(MeshVertex, position)), rhi::VertexFormat::Float3},
        {1, static_cast<u32>(offsetof(MeshVertex, normal)), rhi::VertexFormat::Float3},
        {2, static_cast<u32>(offsetof(MeshVertex, uv)), rhi::VertexFormat::Float2},
        {3, static_cast<u32>(offsetof(MeshVertex, tangent)), rhi::VertexFormat::Float4},
    };
    static const rhi::VertexAttribute skinned_attributes[] = {
        {0, static_cast<u32>(offsetof(MeshVertex, position)), rhi::VertexFormat::Float3},
        {1, static_cast<u32>(offsetof(MeshVertex, normal)), rhi::VertexFormat::Float3},
        {2, static_cast<u32>(offsetof(MeshVertex, uv)), rhi::VertexFormat::Float2},
        {3, static_cast<u32>(offsetof(MeshVertex, tangent)), rhi::VertexFormat::Float4},
        {4, static_cast<u32>(offsetof(MeshVertex, joints)), rhi::VertexFormat::Float4},
        {5, static_cast<u32>(offsetof(MeshVertex, weights)), rhi::VertexFormat::Float4},
    };

    const auto make_pipeline = [&](const std::vector<u8>& vertex_code,
                                   std::span<const rhi::VertexAttribute> attributes,
                                   const rhi::DescriptorSetLayout* skin_layout) {
        const rhi::DescriptorSetLayout* layouts[3] = {&camera_layout, &material_layout, skin_layout};
        const u32 layout_count = skin_layout != nullptr ? 3u : 2u;
        rhi::PipelineDesc desc;
        desc.vertex_spirv = vertex_code;
        desc.fragment_spirv = fragment;
        desc.attributes = attributes;
        desc.descriptor_layouts = std::span<const rhi::DescriptorSetLayout*>(layouts, layout_count);
        desc.vertex_stride = sizeof(MeshVertex);
        desc.depth_test = true;
        desc.depth_write = false;
        desc.depth_compare = rhi::CompareOp::LessOrEqual;
        desc.cull_back_faces = false;
        desc.cull_front_faces = false;
        desc.use_swapchain_format = false;
        desc.color_format = rhi::TextureFormat::Rgba8Unorm;
        desc.depth_attachment = true;
        desc.depth_format = rhi::TextureFormat::Depth32Float;
        desc.color_attachment_count = 1;
        return device.create_pipeline(desc);
    };

    static_pipeline_ = make_pipeline(static_vertex, static_attributes, nullptr);
    skinned_pipeline_ = make_pipeline(skinned_vertex, skinned_attributes, nullptr);
    if (skin_cache_layout != nullptr && !skin_cache_vertex.empty()) {
        skin_cache_pipeline_ = make_pipeline(skin_cache_vertex, static_attributes, skin_cache_layout);
    }
    if (!static_pipeline_ || !skinned_pipeline_) {
        WHALE_LOG_ERROR("outline", "failed to create the outline mask pipelines");
        return false;
    }
    return true;
}

void OutlineMaskPass::destroy() {
    skin_cache_pipeline_.reset();
    skinned_pipeline_.reset();
    static_pipeline_.reset();
    device_ = nullptr;
}

bool OutlineMaskPass::valid() const {
    return device_ != nullptr && static_pipeline_ != nullptr && skinned_pipeline_ != nullptr;
}

rhi::Pipeline* OutlineMaskPass::pipeline(bool skinned, bool skin_cache) const {
    if (skin_cache && skin_cache_pipeline_) {
        return skin_cache_pipeline_.get();
    }
    return skinned ? skinned_pipeline_.get() : static_pipeline_.get();
}

} // namespace whale::renderer
