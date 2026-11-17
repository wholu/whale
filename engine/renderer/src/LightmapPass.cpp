// LightmapPass.cpp - GPU side of the lightmap lane.
//
// This unit owns two pipelines and no baking: the fullscreen apply pass that decodes the baked
// atlases into the lit HDR image, and the raster pipeline used by the UV prepass. The CPU
// encode/pack contract lives in Lightmap.cpp and LightmapBake.cpp; the math mirror lives in
// shaders/glsl/lightmap.glsl.

#include "whale/renderer/LightmapPass.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>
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

// std140 mirror of ApplyParams in lightmap_apply.comp.
struct ApplyParams {
    Vec4 viewport{}; // xy = pixels, zw = 1 / pixels
    Vec4 params{};   // x = quality (1 = HQ), y = intensity, z = data count, w = flags
    Vec4 misc{};     // x = 1/pi, yzw reserved
};

constexpr f32 kInversePi = 0.31830988618379067154f;

// Apply flag bits shared with the shader.
enum ApplyFlags : u32 {
    ApplyFlagAlbedo = 1u << 0,
    ApplyFlagNormal = 1u << 1,
    ApplyFlagDepth = 1u << 2,
};

} // namespace

LightmapApplyPass::LightmapApplyPass() = default;
LightmapApplyPass::~LightmapApplyPass() = default;

bool LightmapApplyPass::create(rhi::Device& device, const std::filesystem::path& compute_shader) {
    destroy();
    device_ = &device;

    static const rhi::DescriptorBinding params_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding gbuffer_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding scene_data_bindings[] = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding output_bindings[] = {
        {0, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
    };

    params_layout_ = device.create_descriptor_set_layout(params_bindings);
    gbuffer_layout_ = device.create_descriptor_set_layout(gbuffer_bindings);
    scene_data_layout_ = device.create_descriptor_set_layout(scene_data_bindings);
    output_layout_ = device.create_descriptor_set_layout(output_bindings);
    if (!params_layout_ || !gbuffer_layout_ || !scene_data_layout_ || !output_layout_) {
        WHALE_LOG_ERROR("lightmap", "failed to create the lightmap apply descriptor layouts");
        destroy();
        return false;
    }

    rhi::SamplerDesc linear_desc;
    linear_desc.linear = true;
    linear_desc.repeat = false;
    linear_desc.mip_linear = false;
    linear_sampler_ = device.create_sampler(linear_desc);

    rhi::SamplerDesc point_desc;
    point_desc.linear = false;
    point_desc.repeat = false;
    point_desc.mip_linear = false;
    point_sampler_ = device.create_sampler(point_desc);
    if (!linear_sampler_ || !point_sampler_) {
        WHALE_LOG_ERROR("lightmap", "failed to create the lightmap apply samplers");
        destroy();
        return false;
    }

    // 1x1 white fallback for the optional GBuffer inputs. The shader's flag bits mean it is
    // never actually sampled; it only keeps every descriptor binding populated.
    rhi::TextureDesc white_desc;
    white_desc.width = 1;
    white_desc.height = 1;
    white_desc.format = rhi::TextureFormat::Rgba8Unorm;
    white_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    white_desc.name = "lightmap_apply_white";
    white_ = device.create_texture(white_desc);
    const u8 white[4] = {255, 255, 255, 255};
    if (!white_ || !device.upload_texture(*white_, white, sizeof(white))) {
        WHALE_LOG_ERROR("lightmap", "failed to create the lightmap apply fallback texture");
        destroy();
        return false;
    }

    const std::vector<u8> code = read_binary_file(compute_shader);
    if (code.empty()) {
        WHALE_LOG_ERROR("lightmap", "failed to read '{}'", compute_shader.string());
        destroy();
        return false;
    }

    const rhi::DescriptorSetLayout* layouts[] = {
        params_layout_.get(), gbuffer_layout_.get(), scene_data_layout_.get(), output_layout_.get()};
    rhi::ComputePipelineDesc desc;
    desc.spirv = code;
    desc.descriptor_layouts = layouts;
    desc.name = "lightmap.apply";
    pipeline_ = device.create_compute_pipeline(desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("lightmap", "failed to create the lightmap apply pipeline");
        destroy();
        return false;
    }
    return true;
}

void LightmapApplyPass::destroy() {
    slots_ = {};
    pipeline_.reset();
    white_.reset();
    point_sampler_.reset();
    linear_sampler_.reset();
    output_layout_.reset();
    scene_data_layout_.reset();
    gbuffer_layout_.reset();
    params_layout_.reset();
    device_ = nullptr;
}

bool LightmapApplyPass::valid() const {
    return device_ != nullptr && pipeline_ != nullptr;
}

TextureHandle LightmapApplyPass::add_to_graph(FrameGraph& graph,
                                              const LightmapApplyInputs& inputs,
                                              const LightmapApplySettings& settings) {
    if (!valid() || !settings.enabled || !inputs.valid()) {
        return FrameGraph::kInvalid;
    }

    rhi::Texture* scene = graph.texture(inputs.scene_color);
    rhi::Texture* uv = graph.texture(inputs.lightmap_uv);
    rhi::Texture* atlas0 = graph.texture(inputs.atlas0);
    rhi::Texture* atlas1 = graph.texture(inputs.atlas1);
    if (scene == nullptr || uv == nullptr || atlas0 == nullptr || atlas1 == nullptr) {
        WHALE_LOG_ERROR("lightmap", "apply pass could not resolve the required textures");
        return FrameGraph::kInvalid;
    }

    rhi::Texture* albedo = nullptr;
    rhi::Texture* normal = nullptr;
    rhi::Texture* depth = nullptr;
    if (inputs.albedo != FrameGraph::kInvalid) {
        albedo = graph.texture(inputs.albedo);
    }
    if (inputs.normal != FrameGraph::kInvalid) {
        normal = graph.texture(inputs.normal);
    }
    if (inputs.depth != FrameGraph::kInvalid) {
        depth = graph.texture(inputs.depth);
    }

    const u32 width = scene->width();
    const u32 height = scene->height();
    if (width == 0 || height == 0) {
        return FrameGraph::kInvalid;
    }

    rhi::TextureDesc output_desc;
    output_desc.width = width;
    output_desc.height = height;
    output_desc.format = rhi::TextureFormat::Rgba16Float;
    output_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                        rhi::TextureUsage::TransferSrc;
    output_desc.name = "lightmap_apply";
    const TextureHandle output = graph.create_texture(output_desc);
    if (output == FrameGraph::kInvalid) {
        WHALE_LOG_ERROR("lightmap", "failed to allocate the lightmap apply target");
        return FrameGraph::kInvalid;
    }
    rhi::Texture* lit = graph.texture(output);
    if (lit == nullptr) {
        return FrameGraph::kInvalid;
    }

    quality_ = settings.quality;
    intensity_ = std::max(settings.intensity, 0.0f);
    // The UV target stores (index + 1) / 255 in a half-float channel. 255 records is the exact
    // representable ceiling; larger inputs keep the first 255 and leave the rest unbaked.
    data_count_ = static_cast<f32>(std::min<usize>(settings.scene_data.size(), 255u));
    flags_ = (albedo != nullptr ? ApplyFlagAlbedo : 0u) |
             (normal != nullptr ? ApplyFlagNormal : 0u) |
             (depth != nullptr ? ApplyFlagDepth : 0u);

    const u64 scene_data_bytes =
        std::max<u64>(static_cast<u64>(settings.scene_data.size()), 1u) * kLightmapSceneDataBytes;
    for (FrameSlot& slot : slots_) {
        if (!slot.params) {
            slot.params = device_->create_buffer(nullptr, sizeof(ApplyParams),
                                                 rhi::BufferUsage::Uniform);
        }
        if (!slot.params) {
            WHALE_LOG_ERROR("lightmap", "failed to allocate lightmap apply parameters");
            return FrameGraph::kInvalid;
        }
        if (!slot.scene_data || slot.scene_data_capacity < scene_data_bytes) {
            slot.scene_data = device_->create_buffer(nullptr, scene_data_bytes,
                                                     rhi::BufferUsage::Storage);
            slot.scene_data_capacity = scene_data_bytes;
        }
        if (!slot.scene_data) {
            WHALE_LOG_ERROR("lightmap", "failed to allocate the lightmap scene-data buffer");
            return FrameGraph::kInvalid;
        }
        if (settings.scene_data.empty()) {
            const LightmapSceneData zero{};
            (void)slot.scene_data->write(&zero, sizeof(zero));
        } else {
            (void)slot.scene_data->write(settings.scene_data.data(),
                                         static_cast<u64>(settings.scene_data.size()) *
                                             kLightmapSceneDataBytes);
        }

        slot.params_set = device_->create_descriptor_set(*params_layout_);
        slot.gbuffer_set = device_->create_descriptor_set(*gbuffer_layout_);
        slot.scene_data_set = device_->create_descriptor_set(*scene_data_layout_);
        slot.output_set = device_->create_descriptor_set(*output_layout_);
        if (!slot.params_set || !slot.gbuffer_set || !slot.scene_data_set || !slot.output_set) {
            WHALE_LOG_ERROR("lightmap", "failed to allocate the lightmap apply descriptor sets");
            return FrameGraph::kInvalid;
        }

        slot.params_set->write_uniform_buffer(0, *slot.params, sizeof(ApplyParams));
        slot.params_set->write_combined_image_sampler(1, *uv, *point_sampler_);
        slot.params_set->write_combined_image_sampler(2, *atlas0, *linear_sampler_);
        slot.params_set->write_combined_image_sampler(3, *atlas1, *linear_sampler_);
        slot.params_set->write_combined_image_sampler(4, *scene, *point_sampler_);

        slot.gbuffer_set->write_combined_image_sampler(
            0, albedo != nullptr ? *albedo : *white_, *point_sampler_);
        slot.gbuffer_set->write_combined_image_sampler(
            1, normal != nullptr ? *normal : *white_, *point_sampler_);
        slot.gbuffer_set->write_combined_image_sampler(
            2, depth != nullptr ? *depth : *white_, *point_sampler_);

        slot.scene_data_set->write_storage_buffer(0, *slot.scene_data,
                                                  slot.scene_data_capacity);
        slot.output_set->write_storage_image(0, *lit);
    }

    std::vector<TextureHandle> reads = {inputs.scene_color, inputs.lightmap_uv, inputs.atlas0,
                                        inputs.atlas1};
    if (albedo != nullptr) {
        reads.push_back(inputs.albedo);
    }
    if (normal != nullptr) {
        reads.push_back(inputs.normal);
    }
    if (depth != nullptr) {
        reads.push_back(inputs.depth);
    }
    const std::array<TextureHandle, 1> writes = {output};
    graph.add_compute_pass("lightmap.apply", reads, writes,
                           [this, width, height](rhi::CommandList& commands) {
                               record(commands, device_->frame_index(), width, height);
                           });
    return output;
}

void LightmapApplyPass::record(rhi::CommandList& commands, u64 frame_index, u32 width,
                               u32 height) {
    if (pipeline_ == nullptr) {
        return;
    }
    FrameSlot& slot = slots_[static_cast<usize>(frame_index % kFramesInFlight)];
    if (!slot.params || !slot.params_set || !slot.gbuffer_set || !slot.scene_data_set ||
        !slot.output_set) {
        return;
    }

    ApplyParams params{};
    params.viewport = Vec4(static_cast<f32>(width), static_cast<f32>(height),
                           1.0f / static_cast<f32>(width), 1.0f / static_cast<f32>(height));
    params.params = Vec4(quality_ == LightmapQuality::High ? 1.0f : 0.0f, intensity_,
                         data_count_, static_cast<f32>(flags_));
    params.misc = Vec4(kInversePi, 0.0f, 0.0f, 0.0f);
    (void)slot.params->write(&params, sizeof(params));

    commands.bind_compute_pipeline(*pipeline_);
    commands.bind_compute_descriptor_set(Bindings::kParamsSet, *slot.params_set);
    commands.bind_compute_descriptor_set(Bindings::kGBufferSet, *slot.gbuffer_set);
    commands.bind_compute_descriptor_set(Bindings::kSceneDataSet, *slot.scene_data_set);
    commands.bind_compute_descriptor_set(Bindings::kOutputSet, *slot.output_set);
    commands.dispatch((width + kGroupSize - 1) / kGroupSize,
                      (height + kGroupSize - 1) / kGroupSize, 1);
}

LightmapUvPass::LightmapUvPass() = default;
LightmapUvPass::~LightmapUvPass() = default;

bool LightmapUvPass::create(rhi::Device& device, const std::filesystem::path& shader_directory,
                            const rhi::DescriptorSetLayout& camera_layout,
                            const rhi::DescriptorSetLayout& material_layout,
                            std::span<const rhi::VertexAttribute> attributes, u32 vertex_stride,
                            bool depth_test) {
    destroy();
    device_ = &device;

    const std::vector<u8> vertex_code = read_binary_file(shader_directory / "lightmap_uv.vert.spv");
    const std::vector<u8> fragment_code =
        read_binary_file(shader_directory / "lightmap_uv.frag.spv");
    if (vertex_code.empty() || fragment_code.empty()) {
        WHALE_LOG_ERROR("lightmap", "failed to read the lightmap UV prepass shaders from '{}'",
                      shader_directory.string());
        destroy();
        return false;
    }

    const rhi::DescriptorSetLayout* layouts[] = {&camera_layout, &material_layout};
    rhi::PipelineDesc desc;
    desc.vertex_spirv = vertex_code;
    desc.fragment_spirv = fragment_code;
    desc.attributes = attributes;
    desc.descriptor_layouts = layouts;
    desc.vertex_stride = vertex_stride;
    desc.depth_test = depth_test;
    desc.depth_write = false;
    desc.depth_compare = rhi::CompareOp::LessOrEqual;
    desc.cull_back_faces = false;
    desc.cull_front_faces = false;
    desc.use_swapchain_format = false;
    desc.color_format = rhi::TextureFormat::Rgba16Float;
    desc.depth_attachment = depth_test;
    desc.depth_format = rhi::TextureFormat::Depth32Float;
    desc.color_attachment_count = 1;
    pipeline_ = device.create_pipeline(desc);
    if (!pipeline_) {
        WHALE_LOG_ERROR("lightmap", "failed to create the lightmap UV prepass pipeline");
        destroy();
        return false;
    }
    return true;
}

void LightmapUvPass::destroy() {
    pipeline_.reset();
    device_ = nullptr;
}

bool LightmapUvPass::valid() const {
    return device_ != nullptr && pipeline_ != nullptr;
}

void LightmapUvPass::bind(rhi::CommandList& commands) const {
    if (pipeline_) {
        commands.bind_pipeline(*pipeline_);
    }
}

} // namespace whale::renderer
