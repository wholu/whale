// PlanarReflectionPass.cpp - RHI resources for the planar-reflection capture prefilter.
//
// The CPU math lives in PlanarReflection.cpp; this unit reads the two SPIR-V modules, owns the
// descriptor layout/sampler/pipeline and the per-frame parameter ring, and adds the graph node.

#include "whale/renderer/PlanarReflection.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <vector>

namespace whale::renderer {
namespace {

std::vector<u8> read_shader(const std::filesystem::path& path) {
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

struct PrefilterParams {
    Vec4 plane{};
    Vec4 camera_position{};
    Mat4 inverse_view_projection = Mat4::identity();
    Vec4 params{};
    Vec4 screen{};
};

} // namespace

PlanarReflectionPass::PlanarReflectionPass() = default;
PlanarReflectionPass::~PlanarReflectionPass() = default;

bool PlanarReflectionPass::create(rhi::Device& device,
                                  const std::filesystem::path& shader_directory) {
    destroy();
    device_ = &device;

    const std::vector<u8> vertex_code = read_shader(shader_directory / "fullscreen.vert.spv");
    const std::vector<u8> fragment_code =
        read_shader(shader_directory / "planar_reflection_prefilter.frag.spv");
    if (vertex_code.empty() || fragment_code.empty()) {
        WHALE_LOG_ERROR("planar", "failed to read the planar reflection prefilter shaders from '{}'",
                      shader_directory.string());
        destroy();
        return false;
    }

    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    layout_ = device.create_descriptor_set_layout(bindings);

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    linear_sampler_ = device.create_sampler(sampler_desc);
    if (!layout_ || !linear_sampler_) {
        WHALE_LOG_ERROR("planar", "failed to create the planar reflection prefilter layout");
        destroy();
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
        WHALE_LOG_ERROR("planar", "failed to create the planar reflection prefilter pipeline");
        destroy();
        return false;
    }
    return valid();
}

void PlanarReflectionPass::destroy() {
    for (FrameSlot& slot : slots_) {
        slot.set.reset();
        slot.params.reset();
    }
    pipeline_.reset();
    linear_sampler_.reset();
    layout_.reset();
    device_ = nullptr;
}

bool PlanarReflectionPass::valid() const {
    return device_ != nullptr && layout_ != nullptr && linear_sampler_ != nullptr &&
           pipeline_ != nullptr;
}

TextureHandle PlanarReflectionPass::add_to_graph(
    FrameGraph& graph, const PlanarReflectionCamera& camera, const ReflectionPlane& plane,
    const PlanarReflectionCapture& capture, const PlanarReflectionPrefilterSettings& settings) {
    if (!valid() || !settings.enabled) {
        return FrameGraph::kInvalid;
    }

    const PlanarReflectionView view = build_planar_reflection_view(camera, plane);
    if (!view.valid) {
        return FrameGraph::kInvalid;
    }

    rhi::Texture* capture_color = graph.texture(capture.color);
    rhi::Texture* capture_depth = graph.texture(capture.depth);
    if (capture_color == nullptr || capture_depth == nullptr) {
        WHALE_LOG_ERROR("planar", "prefilter requires the capture color and depth targets");
        return FrameGraph::kInvalid;
    }
    width_ = capture_color->width();
    height_ = capture_color->height();
    if (width_ == 0 || height_ == 0) {
        return FrameGraph::kInvalid;
    }

    plane_ = plane;
    camera_position_ = view.position;
    inverse_view_projection_ = view.view_projection().inverse();
    kernel_radius_ = std::clamp(settings.prefilter_roughness, 0.0f, 0.04f) * 0.5f *
                     static_cast<f32>(width_);
    inverse_roughness_distance_ =
        1.0f / std::max(settings.prefilter_roughness_distance, 1.0e-3f);

    rhi::TextureDesc desc;
    desc.width = width_;
    desc.height = height_;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                 rhi::TextureUsage::TransferSrc;
    desc.name = "planar_reflection_prefiltered";
    const TextureHandle output = graph.create_texture(desc);
    if (output == FrameGraph::kInvalid) {
        WHALE_LOG_ERROR("planar", "failed to allocate the prefiltered reflection target");
        return FrameGraph::kInvalid;
    }

    for (FrameSlot& slot : slots_) {
        slot.params = device_->create_buffer(nullptr, sizeof(PrefilterParams), rhi::BufferUsage::Uniform);
        slot.set = device_->create_descriptor_set(*layout_);
        if (!slot.params || !slot.set) {
            WHALE_LOG_ERROR("planar", "failed to allocate prefilter parameters");
            return FrameGraph::kInvalid;
        }
        slot.set->write_uniform_buffer(0, *slot.params, sizeof(PrefilterParams));
        slot.set->write_combined_image_sampler(1, *capture_color, *linear_sampler_);
        slot.set->write_combined_image_sampler(2, *capture_depth, *linear_sampler_);
    }

    FrameGraph::RasterTargets targets;
    targets.color = output;
    targets.load_color = false;
    targets.clear = {0.0f, 0.0f, 0.0f, 0.0f};
    graph.add_raster_pass("planar.prefilter", targets,
                          [this](rhi::CommandList& commands) {
                              record(commands, device_->frame_index());
                          });
    graph.add_read("planar.prefilter", capture.color);
    graph.add_read("planar.prefilter", capture.depth);
    return output;
}

void PlanarReflectionPass::record(rhi::CommandList& commands, u64 frame_index) {
    const u32 slot_index = static_cast<u32>(frame_index % kFramesInFlight);
    FrameSlot& slot = slots_[slot_index];
    if (!pipeline_ || !slot.set || !slot.params) {
        return;
    }

    PrefilterParams params{};
    params.plane = Vec4(plane_.normal, plane_.distance);
    params.camera_position = Vec4(camera_position_, 0.0f);
    params.inverse_view_projection = inverse_view_projection_;
    params.params = Vec4(kernel_radius_, inverse_roughness_distance_,
                         kernel_radius_ > 0.5f ? 1.0f : 0.0f, 0.0f);
    params.screen = Vec4(static_cast<f32>(width_), static_cast<f32>(height_),
                         1.0f / static_cast<f32>(width_), 1.0f / static_cast<f32>(height_));
    (void)slot.params->write(&params, sizeof(params));

    commands.bind_pipeline(*pipeline_);
    commands.bind_descriptor_set(0, *slot.set);
    commands.set_viewport(0.0f, static_cast<f32>(height_), static_cast<f32>(width_),
                          -static_cast<f32>(height_));
    commands.set_scissor(0, 0, width_, height_);
    commands.draw(3);
}

} // namespace whale::renderer
