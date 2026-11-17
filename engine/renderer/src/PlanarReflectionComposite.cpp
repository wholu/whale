// PlanarReflectionComposite.cpp - receive-side fullscreen pass for planar reflections.
//
// Split from PlanarReflectionPass.cpp: this unit owns the composite descriptor layout, the
// fallback texture for missing GBuffer inputs, and the graph node. The receiver math itself is
// in planar_reflection_composite.frag; the CPU fade contract is in PlanarReflection.cpp.

#include "whale/renderer/PlanarReflection.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <vector>

namespace whale::renderer {
namespace {

constexpr f32 kDegreesToRadians = 3.14159265358979323846f / 180.0f;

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

struct CompositeParams {
    Vec4 plane{};
    Vec4 camera_position{};
    Mat4 main_view_projection = Mat4::identity();
    Mat4 inverse_view_projection = Mat4::identity();
    Vec4 fade0{};
    Vec4 axis_x{};
    Vec4 axis_y{};
    Vec4 fade1{};
    Vec4 origin_strength{};
    Vec4 screen{};
    Vec4 flags{};
};

[[nodiscard]] Vec3 safe_axis(const Vec3& value, const Vec3& fallback) {
    const Vec3 unit = normalize(value);
    return length_squared(unit) > 0.0f ? unit : fallback;
}

} // namespace

PlanarReflectionComposite::PlanarReflectionComposite() = default;
PlanarReflectionComposite::~PlanarReflectionComposite() = default;

bool PlanarReflectionComposite::create(rhi::Device& device,
                                       const std::filesystem::path& shader_directory) {
    destroy();
    device_ = &device;

    const std::vector<u8> vertex_code = read_shader(shader_directory / "fullscreen.vert.spv");
    const std::vector<u8> fragment_code =
        read_shader(shader_directory / "planar_reflection_composite.frag.spv");
    if (vertex_code.empty() || fragment_code.empty()) {
        WHALE_LOG_ERROR("planar", "failed to read the planar reflection composite shaders from '{}'",
                      shader_directory.string());
        destroy();
        return false;
    }

    static const rhi::DescriptorBinding bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {5, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    layout_ = device.create_descriptor_set_layout(bindings);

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

    rhi::TextureDesc white_desc;
    white_desc.width = 1;
    white_desc.height = 1;
    white_desc.format = rhi::TextureFormat::Rgba8Unorm;
    white_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    white_desc.name = "planar_reflection_white";
    white_ = device.create_texture(white_desc);
    const u8 white[4] = {255, 255, 255, 255};
    if (!white_ || !device.upload_texture(*white_, white, sizeof(white))) {
        WHALE_LOG_ERROR("planar", "failed to create the planar reflection fallback texture");
        destroy();
        return false;
    }

    if (!layout_ || !linear_sampler_ || !point_sampler_) {
        WHALE_LOG_ERROR("planar", "failed to create the planar reflection composite layout");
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
        WHALE_LOG_ERROR("planar", "failed to create the planar reflection composite pipeline");
        destroy();
        return false;
    }
    return valid();
}

void PlanarReflectionComposite::destroy() {
    for (FrameSlot& slot : slots_) {
        slot.set.reset();
        slot.params.reset();
    }
    pipeline_.reset();
    white_.reset();
    point_sampler_.reset();
    linear_sampler_.reset();
    layout_.reset();
    device_ = nullptr;
}

bool PlanarReflectionComposite::valid() const {
    return device_ != nullptr && layout_ != nullptr && linear_sampler_ != nullptr &&
           point_sampler_ != nullptr && white_ != nullptr && pipeline_ != nullptr;
}

TextureHandle PlanarReflectionComposite::add_to_graph(
    FrameGraph& graph, const PlanarReflectionCompositeInputs& inputs,
    const PlanarReflectionCompositeSettings& settings) {
    if (!valid() || !settings.enabled) {
        return FrameGraph::kInvalid;
    }

    const PlanarReflectionView view = build_planar_reflection_view(settings.camera, settings.plane);
    if (!view.valid) {
        return FrameGraph::kInvalid;
    }

    rhi::Texture* scene = graph.texture(inputs.scene_color);
    rhi::Texture* reflection = graph.texture(inputs.reflection);
    rhi::Texture* depth = graph.texture(inputs.depth);
    if (scene == nullptr || reflection == nullptr || depth == nullptr) {
        WHALE_LOG_ERROR("planar", "composite requires scene color, reflection and depth");
        return FrameGraph::kInvalid;
    }
    rhi::Texture* normals =
        inputs.normals != FrameGraph::kInvalid ? graph.texture(inputs.normals) : nullptr;
    rhi::Texture* material =
        inputs.material != FrameGraph::kInvalid ? graph.texture(inputs.material) : nullptr;

    width_ = scene->width();
    height_ = scene->height();
    if (width_ == 0 || height_ == 0) {
        return FrameGraph::kInvalid;
    }

    main_view_projection_ = settings.camera.projection * settings.camera.view;
    inverse_view_projection_ = main_view_projection_.inverse();
    camera_position_ = settings.camera.position;
    plane_ = settings.plane;
    fades_ = settings.fades;
    strength_ = std::clamp(settings.strength, 0.0f, 1.0f);
    default_roughness_ = std::clamp(settings.default_roughness, 0.0f, 1.0f);
    normal_distortion_strength_ = std::clamp(settings.normal_distortion_strength, 0.0f, 1000.0f);
    flags_ = (normals != nullptr ? 1u : 0u) |
             (material != nullptr && settings.material_has_roughness ? 2u : 0u) |
             (settings.normals_encoded ? 4u : 0u);

    rhi::TextureDesc desc;
    desc.width = width_;
    desc.height = height_;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                 rhi::TextureUsage::TransferSrc;
    desc.name = "planar_reflection_composite";
    const TextureHandle output = graph.create_texture(desc);
    if (output == FrameGraph::kInvalid) {
        WHALE_LOG_ERROR("planar", "failed to allocate the composited reflection target");
        return FrameGraph::kInvalid;
    }

    for (FrameSlot& slot : slots_) {
        slot.params = device_->create_buffer(nullptr, sizeof(CompositeParams), rhi::BufferUsage::Uniform);
        slot.set = device_->create_descriptor_set(*layout_);
        if (!slot.params || !slot.set) {
            WHALE_LOG_ERROR("planar", "failed to allocate composite parameters");
            return FrameGraph::kInvalid;
        }
        slot.set->write_uniform_buffer(0, *slot.params, sizeof(CompositeParams));
        slot.set->write_combined_image_sampler(1, *reflection, *linear_sampler_);
        slot.set->write_combined_image_sampler(2, *depth, *point_sampler_);
        slot.set->write_combined_image_sampler(
            3, normals != nullptr ? *normals : *white_, *point_sampler_);
        slot.set->write_combined_image_sampler(
            4, material != nullptr ? *material : *white_, *point_sampler_);
        slot.set->write_combined_image_sampler(5, *scene, *linear_sampler_);
    }

    FrameGraph::RasterTargets targets;
    targets.color = output;
    targets.load_color = false;
    targets.clear = {0.0f, 0.0f, 0.0f, 1.0f};
    graph.add_raster_pass("planar.composite", targets,
                          [this](rhi::CommandList& commands) {
                              record(commands, device_->frame_index());
                          });
    graph.add_read("planar.composite", inputs.scene_color);
    graph.add_read("planar.composite", inputs.reflection);
    graph.add_read("planar.composite", inputs.depth);
    if (normals != nullptr) {
        graph.add_read("planar.composite", inputs.normals);
    }
    if (material != nullptr) {
        graph.add_read("planar.composite", inputs.material);
    }
    return output;
}

void PlanarReflectionComposite::record(rhi::CommandList& commands, u64 frame_index) {
    const u32 slot_index = static_cast<u32>(frame_index % kFramesInFlight);
    FrameSlot& slot = slots_[slot_index];
    if (!pipeline_ || !slot.set || !slot.params) {
        return;
    }

    const f32 span = std::max(fades_.distance_end - fades_.distance_start, 1.0e-3f);
    const f32 distance_scale = 1.0f / span;
    const f32 distance_offset = -fades_.distance_start * distance_scale;

    const f32 start_degrees = std::clamp(fades_.angle_start_degrees, 0.1f, 89.9f);
    const f32 end_degrees = std::clamp(fades_.angle_end_degrees, start_degrees + 0.1f, 89.9f);
    const f32 cos_start = std::cos(start_degrees * kDegreesToRadians);
    const f32 cos_end = std::cos(end_degrees * kDegreesToRadians);
    const f32 angle_scale = 1.0f / std::max(cos_start - cos_end, 1.0e-3f);
    const f32 angle_offset = -cos_end * angle_scale;

    CompositeParams params{};
    params.plane = Vec4(plane_.normal, plane_.distance);
    params.camera_position = Vec4(camera_position_, 0.0f);
    params.main_view_projection = main_view_projection_;
    params.inverse_view_projection = inverse_view_projection_;
    params.fade0 = Vec4(distance_scale, distance_offset, normal_distortion_strength_, 0.0f);
    params.axis_x = Vec4(safe_axis(fades_.axis_x, Vec3{1.0f, 0.0f, 0.0f}), fades_.extent_x);
    params.axis_y = Vec4(safe_axis(fades_.axis_y, Vec3{0.0f, 0.0f, 1.0f}), fades_.extent_y);
    params.fade1 = Vec4(angle_scale, angle_offset, fades_.roughness_start,
                        fades_.roughness_rate);
    params.origin_strength = Vec4(fades_.origin, strength_);
    params.screen = Vec4(static_cast<f32>(width_), static_cast<f32>(height_),
                         1.0f / static_cast<f32>(width_), 1.0f / static_cast<f32>(height_));
    params.flags = Vec4((flags_ & 1u) != 0u ? 1.0f : 0.0f,
                        (flags_ & 2u) != 0u ? 1.0f : 0.0f,
                        (flags_ & 4u) != 0u ? 1.0f : 0.0f, default_roughness_);
    (void)slot.params->write(&params, sizeof(params));

    commands.bind_pipeline(*pipeline_);
    commands.bind_descriptor_set(0, *slot.set);
    commands.set_viewport(0.0f, static_cast<f32>(height_), static_cast<f32>(width_),
                          -static_cast<f32>(height_));
    commands.set_scissor(0, 0, width_, height_);
    commands.draw(3);
}

} // namespace whale::renderer
