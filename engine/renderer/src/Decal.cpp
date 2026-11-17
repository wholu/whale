#include "whale/renderer/Decal.h"

#include "whale/renderer/FrameGraph.h"

#include "whale/core/Log.h"
#include "whale/math/Math.h"

#include <array>
#include <fstream>
#include <limits>
#include <utility>
#include <vector>

namespace whale::renderer {

// --- GPU ---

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
    std::vector<u8> data(static_cast<usize>(size));
    file.seekg(0, std::ios::beg);
    file.read(reinterpret_cast<char*>(data.data()), size);
    if (!file) {
        return {};
    }
    return data;
}

} // namespace

DecalTargets add_decal_targets(FrameGraph& graph, u32 width, u32 height) {
    constexpr rhi::TextureUsage usage =
        rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    rhi::TextureDesc desc;
    desc.width = width;
    desc.height = height;
    desc.usage = usage;
    DecalTargets targets;
    desc.format = DecalFormats::kAlbedo;
    desc.name = "decal_albedo";
    targets.albedo = graph.create_texture(desc);
    desc.format = DecalFormats::kNormal;
    desc.name = "decal_normal";
    targets.normal = graph.create_texture(desc);
    desc.format = DecalFormats::kMaterial;
    desc.name = "decal_material";
    targets.material = graph.create_texture(desc);
    targets.width = width;
    targets.height = height;
    if (!targets.valid()) {
        WHALE_LOG_ERROR("decal", "failed to create one or more decal DBuffer targets");
        return {};
    }
    return targets;
}
DecalPass::DecalPass() = default;
DecalPass::~DecalPass() = default;
bool DecalPass::create(rhi::Device& device, const std::filesystem::path& vertex_shader,
                       const std::filesystem::path& fragment_shader,
                       const rhi::DescriptorSetLayout* frame_layout, const rhi::Texture* atlas_albedo,
                       const rhi::Texture* atlas_normal) {
    destroy();
    if (frame_layout == nullptr || atlas_albedo == nullptr || atlas_normal == nullptr) {
        WHALE_LOG_ERROR("decal", "decal pass requires a frame layout and both atlas textures");
        return false;
    }
    device_ = &device;
    const std::vector<u8> vertex_code = read_binary_file(vertex_shader);
    const std::vector<u8> fragment_code = read_binary_file(fragment_shader);
    if (vertex_code.empty() || fragment_code.empty()) {
        WHALE_LOG_ERROR("decal", "failed to read decal shaders");
        destroy();
        return false;
    }
    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer,
         rhi::ShaderStage::Vertex | rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    layout_ = device.create_descriptor_set_layout(bindings);
    if (!layout_) {
        WHALE_LOG_ERROR("decal", "failed to create the decal descriptor layout");
        destroy();
        return false;
    }
    rhi::SamplerDesc atlas_desc;
    atlas_desc.linear = true;
    atlas_desc.repeat = false;
    atlas_desc.mip_linear = false;
    atlas_sampler_ = device.create_sampler(atlas_desc);
    rhi::SamplerDesc depth_desc;
    depth_desc.linear = false;
    depth_desc.repeat = false;
    depth_desc.mip_linear = false;
    depth_sampler_ = device.create_sampler(depth_desc);
    if (!atlas_sampler_ || !depth_sampler_) {
        WHALE_LOG_ERROR("decal", "failed to create decal samplers");
        destroy();
        return false;
    }
    const rhi::DescriptorSetLayout* layouts[] = {frame_layout, layout_.get()};
    rhi::PipelineDesc desc;
    desc.vertex_spirv = vertex_code;
    desc.fragment_spirv = fragment_code;
    desc.descriptor_layouts = layouts;
    desc.vertex_stride = 0;
    desc.depth_test = false;
    desc.depth_write = false;
    // Exactly one hull layer must rasterise per pixel: drawing all 36 triangles without culling
    // would blend both the near and far faces of the volume twice. Culling one side leaves one
    // fragment per pixel for a convex box (winding only chooses which side survives).
    desc.cull_back_faces = true;
    desc.use_swapchain_format = false;
    desc.color_format = DecalFormats::kAlbedo;
    desc.color_format1 = DecalFormats::kNormal;
    desc.color_format2 = DecalFormats::kMaterial;
    desc.color_attachment_count = DecalFormats::kTargetCount;
    desc.depth_attachment = false;
    // Coverage blending on all three DBuffer targets. RHI enables the same source-alpha state
    // the forward path uses; overlapping decals accumulate front-to-back in collection order.
    desc.alpha_blend = true;
    desc.front_face_clockwise = true;
    pipeline_ = device.create_pipeline(desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("decal", "failed to create the decal projection pipeline");
        destroy();
        return false;
    }
    atlas_albedo_ = atlas_albedo;
    atlas_normal_ = atlas_normal;
    return true;
}
void DecalPass::destroy() {
    sets_.fill(nullptr);
    uniforms_.fill(nullptr);
    pipeline_.reset();
    depth_sampler_.reset();
    atlas_sampler_.reset();
    layout_.reset();
    atlas_albedo_ = nullptr;
    atlas_normal_ = nullptr;
    draws_.clear();
    decals_ = {};
    frame_sets_ = {};
    state_ = nullptr;
    last_visible_count_ = 0;
    device_ = nullptr;
}
bool DecalPass::valid() const {
    return device_ != nullptr && layout_ != nullptr && atlas_sampler_ != nullptr &&
           depth_sampler_ != nullptr && pipeline_ != nullptr && atlas_albedo_ != nullptr &&
           atlas_normal_ != nullptr;
}
void DecalPass::add_to_graph(FrameGraph& graph, const DecalTargets& targets, TextureHandle depth,
                             std::span<const DecalDesc> decals,
                             std::span<const rhi::DescriptorSet*> frame_sets,
                             const DecalFrameState* state) {
    if (!valid() || !targets.valid()) {
        WHALE_LOG_ERROR("decal", "add_to_graph called without a valid pass or DBuffer");
        return;
    }
    rhi::Texture* depth_texture = graph.texture(depth);
    if (depth_texture == nullptr) {
        WHALE_LOG_ERROR("decal", "decal pass depth handle does not resolve");
        return;
    }
    for (u32 slot = 0; slot < kRing; ++slot) {
        uniforms_[slot] = device_->create_buffer(nullptr, sizeof(DecalFrameUniforms),
                                                 rhi::BufferUsage::Uniform);
        sets_[slot] = device_->create_descriptor_set(*layout_);
        if (!uniforms_[slot] || !sets_[slot]) {
            WHALE_LOG_ERROR("decal", "failed to allocate decal per-frame resources");
            return;
        }
        sets_[slot]->write_uniform_buffer(0, *uniforms_[slot], sizeof(DecalFrameUniforms));
        sets_[slot]->write_combined_image_sampler(1, *atlas_albedo_, *atlas_sampler_);
        sets_[slot]->write_combined_image_sampler(2, *atlas_normal_, *atlas_sampler_);
        sets_[slot]->write_combined_image_sampler(3, *depth_texture, *depth_sampler_);
    }
    decals_ = decals;
    frame_sets_ = frame_sets;
    state_ = state;
    FrameGraph::RasterTargets raster;
    raster.color = targets.albedo;
    raster.color1 = targets.normal;
    raster.color2 = targets.material;
    raster.load_color = false;
    raster.clear = {0.0f, 0.0f, 0.0f, 0.0f};
    graph.add_raster_pass("decal.project", raster,
                          [this](rhi::CommandList& commands) {
                              record(commands, device_->width(), device_->height());
                          });
    graph.add_read("decal.project", depth);
}
void DecalPass::record(rhi::CommandList& commands, u32 width, u32 height) {
    if (state_ == nullptr || frame_sets_.empty() || decals_.empty()) {
        last_visible_count_ = 0;
        return;
    }
    draws_.resize(kMaxDecals);
    const usize count =
        collect_decals(decals_, state_->camera_position, state_->frustum, draws_);
    last_visible_count_ = static_cast<u32>(count);
    if (count == 0) {
        return;
    }
    DecalFrameUniforms data;
    data.info = Vec4(static_cast<f32>(count), 1.0f, 0.0f, 0.0f);
    data.viewport = Vec4(1.0f / static_cast<f32>(std::max(width, 1u)),
                         1.0f / static_cast<f32>(std::max(height, 1u)),
                         static_cast<f32>(width), static_cast<f32>(height));
    for (usize index = 0; index < count; ++index) {
        const DecalDraw& draw = draws_[index];
        DecalGpuRecord& record = data.decals[index];
        record.world_to_decal = draw.world_to_decal;
        record.decal_to_world = draw.decal_to_world;
        record.atlas_rect = draw.desc.atlas_rect;
        record.tint = draw.desc.tint;
        record.params =
            Vec4(draw.desc.roughness, draw.desc.metallic, draw.desc.normal_strength,
                 draw.desc.volume == DecalVolume::Sphere ? 1.0f : 0.0f);
        record.params2 = Vec4(static_cast<f32>(draw.desc.sort_order), draw.fade, 0.0f, 0.0f);
    }
    const usize frame_slot = static_cast<usize>(device_->frame_index() % frame_sets_.size());
    const usize ring_slot = static_cast<usize>(device_->frame_index() % kRing);
    const rhi::DescriptorSet* frame_set = frame_sets_[frame_slot];
    if (frame_set == nullptr || !uniforms_[ring_slot] || !sets_[ring_slot]) {
        return;
    }
    if (!uniforms_[ring_slot]->write(&data, sizeof(data))) {
        WHALE_LOG_ERROR("decal", "failed to upload the decal frame block");
        return;
    }
    commands.set_viewport(0.0f, static_cast<f32>(height), static_cast<f32>(width),
                          -static_cast<f32>(height));
    commands.set_scissor(0, 0, width, height);
    commands.bind_pipeline(*pipeline_);
    commands.bind_descriptor_set(0, *frame_set);
    commands.bind_descriptor_set(1, *sets_[ring_slot]);
    // 36 box indices; the vertex shader generates the cube from gl_VertexIndex.
    commands.draw(36u, 0u, static_cast<u32>(count));
}

} // namespace whale::renderer
