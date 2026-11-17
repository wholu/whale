// ScreenSpaceSsr.cpp - The SSR pass plus its temporal helpers.
//
// Split out of engine/renderer/src/ScreenSpace.cpp by the module-layout split lane.
// The definitions moved verbatim; the shared helpers now live in
// ScreenSpaceSupport.h.

#include "whale/renderer/ScreenSpace.h"

#include "whale/core/Log.h"
#include "whale/renderer/Glint.h"
#include "whale/renderer/HzbDecision.h"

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


SsrTemporalBox ssr_temporal_box(std::span<const SsrTemporalSample> taps, const Vec3& fallback) {
    SsrTemporalBox box{fallback, fallback};
    bool any = false;
    for (const SsrTemporalSample& tap : taps) {
        if (!(tap.confidence > 0.0f)) {
            continue;
        }
        if (!any) {
            box.minimum = tap.color;
            box.maximum = tap.color;
            any = true;
            continue;
        }
        box.minimum = {std::min(box.minimum.x, tap.color.x), std::min(box.minimum.y, tap.color.y),
                       std::min(box.minimum.z, tap.color.z)};
        box.maximum = {std::max(box.maximum.x, tap.color.x), std::max(box.maximum.y, tap.color.y),
                       std::max(box.maximum.z, tap.color.z)};
    }
    return box;
}

SsrTemporalReject ssr_temporal_reject(const SsrTemporalInputs& inputs,
                                      const SsrTemporalSettings& settings) {
    if (inputs.reset) {
        return SsrTemporalReject::Reset;
    }
    if (!(inputs.surface.depth >= 0.0f) || inputs.surface.depth >= 0.999999f) {
        return SsrTemporalReject::Depth;
    }
    const Vec2 previous_uv = inputs.uv - inputs.velocity;
    if (previous_uv.x < 0.0f || previous_uv.x > 1.0f || previous_uv.y < 0.0f ||
        previous_uv.y > 1.0f) {
        return SsrTemporalReject::Offscreen;
    }
    if (!std::isfinite(inputs.velocity.x) || !std::isfinite(inputs.velocity.y) ||
        length(inputs.velocity) > std::max(settings.max_velocity, 0.0f)) {
        return SsrTemporalReject::Velocity;
    }
    const f32 current_depth =
        linearize_depth(inputs.surface.depth, inputs.near_plane, inputs.far_plane);
    const f32 previous_depth =
        linearize_depth(inputs.reprojected.depth, inputs.near_plane, inputs.far_plane);
    const f32 relative_depth = std::fabs(current_depth - previous_depth) /
                               std::max(std::fabs(current_depth), 1.0e-4f);
    if (relative_depth > std::max(settings.depth_rejection, 0.0f)) {
        return SsrTemporalReject::Depth;
    }
    const f32 current_squared = length_squared(inputs.surface.normal);
    const f32 previous_squared = length_squared(inputs.reprojected.normal);
    if (!(current_squared > 1.0e-12f) || !(previous_squared > 1.0e-12f) ||
        !std::isfinite(current_squared) || !std::isfinite(previous_squared)) {
        return SsrTemporalReject::Normal;
    }
    const Vec3 current_normal = normalize(inputs.surface.normal);
    const Vec3 previous_normal = normalize(inputs.reprojected.normal);
    if (!std::isfinite(current_normal.x) || !std::isfinite(current_normal.y) ||
        !std::isfinite(current_normal.z) || !std::isfinite(previous_normal.x) ||
        !std::isfinite(previous_normal.y) || !std::isfinite(previous_normal.z)) {
        return SsrTemporalReject::Normal;
    }
    if (dot(current_normal, previous_normal) < settings.normal_rejection) {
        return SsrTemporalReject::Normal;
    }
    if (std::fabs(inputs.surface.roughness - inputs.reprojected.roughness) >
        std::max(settings.roughness_rejection, 0.0f)) {
        return SsrTemporalReject::Roughness;
    }
    if (!inputs.history_valid || !(inputs.history.confidence > 0.0f)) {
        return SsrTemporalReject::NoHistory;
    }
    return SsrTemporalReject::None;
}

u32 ssr_max_frames_accumulated(u32 max_frames, f32 roughness) noexcept {
    // Direct `GetMaxFramesAccumulated`:
    //   MaxFrames = lerp(2, MaxFrames, saturate(Roughness / 0.05f));
    //   return MaxFrames;   // HLSL uint assignment truncates toward zero.
    constexpr u32 kMinFrames = 2u;
    if (max_frames < kMinFrames) {
        max_frames = kMinFrames;
    }
    const f32 t = std::fmin(std::fmax(roughness / 0.05f, 0.0f), 1.0f); // NaN -> 0, like saturate
    const f32 blended = 2.0f + (static_cast<f32>(max_frames) - 2.0f) * t;
    const u32 result = static_cast<u32>(blended);
    return std::clamp(result, kMinFrames, max_frames);
}

SsrTemporalResult ssr_temporal_accumulate(const SsrTemporalInputs& inputs,
                                          const SsrTemporalSettings& settings) {
    SsrTemporalResult result{};
    result.color = inputs.current.color;
    result.confidence = inputs.current.confidence;
    result.persistent = inputs.current;
    if (ssr_temporal_reject(inputs, settings) != SsrTemporalReject::None) {
        return result;
    }

    const SsrTemporalBox box =
        ssr_temporal_box(std::span<const SsrTemporalSample>(inputs.neighbourhood), inputs.current.color);
    // A miss is a fallback colour with zero confidence, not a reflection sample. Blending it with
    // history would give the composite a non-zero weight over the already-lit IBL and would let a
    // single miss replace a valid reflection. Mirrors the shader's `!any || !(current.a > 0)`.
    bool any_positive = false;
    for (const SsrTemporalSample& tap : inputs.neighbourhood) {
        if (tap.confidence > 0.0f) {
            any_positive = true;
            break;
        }
    }
    if (!any_positive || !(inputs.current.confidence > 0.0f)) {
        result.color = inputs.current.color;
        result.confidence = 0.0f;
        result.accepted = false;
        // The resolve input is a miss, but the persistent history keeps the last valid sample so
        // an alternating hit/miss pixel does not restart its accumulation every miss.
        result.persistent = inputs.history;
        return result;
    }
    const Vec3 centre = (box.minimum + box.maximum) * 0.5f;
    const f32 scale = std::max(settings.clamp_scale, 0.0f);
    const Vec3 minimum = centre + (box.minimum - centre) * scale;
    const Vec3 maximum = centre + (box.maximum - centre) * scale;
    const Vec3 clamped = clamp_color(inputs.history.color, minimum, maximum);
    result.clamped = clamped.x != inputs.history.color.x || clamped.y != inputs.history.color.y ||
                     clamped.z != inputs.history.color.z;

    const f32 roughness =
        clamp(inputs.surface.roughness / std::max(settings.max_roughness, 1.0e-3f), 0.0f, 1.0f);
    const f32 alpha = clamp(settings.history_alpha + settings.roughness_boost * roughness, 0.0f, 0.98f);
    f32 history_weight = alpha * clamp(inputs.history.confidence, 0.0f, 1.0f);

    // 2 frames; the history weight tapers to zero as the history reaches the cap,
    // so a mirror stops blending stale samples (ghosting) while a rough surface
    // keeps accumulating for the full budget. Disabled (0) keeps v1 bit-identical.
    u32 accumulated_frames = 0u;
    if (settings.max_frames_accumulated > 0u) {
        const u32 cap = ssr_max_frames_accumulated(settings.max_frames_accumulated,
                                                   inputs.surface.roughness);
        accumulated_frames = std::min(inputs.history.frames, cap);
        const f32 taper = accumulated_frames >= cap
                              ? 0.0f
                              : static_cast<f32>(cap - accumulated_frames) / static_cast<f32>(cap);
        history_weight *= taper;
    }
    const f32 current_confidence = clamp(inputs.current.confidence, 0.0f, 1.0f);
    const f32 denominator = current_confidence + history_weight;
    if (!(denominator > 1.0e-5f)) {
        return result;
    }
    result.color =
        (inputs.current.color * current_confidence + clamped * history_weight) / denominator;
    result.confidence =
        clamp(current_confidence + history_weight * (1.0f - current_confidence), 0.0f, 1.0f);
    result.accepted = true;
    result.persistent = SsrTemporalSample{result.color, result.confidence};
    if (settings.max_frames_accumulated > 0u) {
        const u32 cap = ssr_max_frames_accumulated(settings.max_frames_accumulated,
                                                   inputs.surface.roughness);
        result.persistent.frames = std::min(accumulated_frames + 1u, cap);
    }
    return result;
}

Vec2 ssr_temporal_jitter(u32 sample_index) {
    // R2 sequence (Roberts): an additive recurrence with the plastic constant. Sample 0 is the
    // unjittered centre, and the sequence covers the [-0.5, 0.5] cell without repeating. Use f64
    // for the index so a long-running process does not lose the fractional part above 2^24.
    constexpr f64 kPlastic = 1.32471795724474602596;
    const f64 index = static_cast<f64>(sample_index);
    const f64 x = std::fmod(0.5 + index / kPlastic, 1.0);
    const f64 y = std::fmod(0.5 + index / (kPlastic * kPlastic), 1.0);
    return {static_cast<f32>(x - 0.5), static_cast<f32>(y - 0.5)};
}

Vec2 ssr_temporal_jitter(u32 sample_index, u32 tile_x, u32 tile_y,
                         u32 frame_index, u32 bounce_index,
                         u32 max_bounces, bool use_pcg) {
    if (!use_pcg) {
        return ssr_temporal_jitter(sample_index);
    }
    // GetPathRandom16: two dimensions of the stateless path seed map
    // onto the [-0.5, 0.5] jitter cell. sample_index folds into the dimension
    // so successive temporal samples stay decorrelated.
    const Vec3 random = glint_path_random16(
        tile_x, tile_y, sample_index % 3u, frame_index, bounce_index, max_bounces);
    return {random.x - 0.5f, random.y - 0.5f};
}

bool ssr_camera_cut(const Mat4& previous_view, const Mat4& view, f32 max_angle_degrees,
                    f32 max_distance) {
    // In this column-major view matrix the camera back axis is row 2 (m[2], m[6], m[10]) and the
    // up axis is row 1 (m[1], m[5], m[9]); forward is the negated back axis. Comparing both axes
    // catches pure roll, which keeps the forward vector unchanged.
    const Vec3 previous_forward =
        normalize(-Vec3{previous_view.m[2], previous_view.m[6], previous_view.m[10]});
    const Vec3 forward = normalize(-Vec3{view.m[2], view.m[6], view.m[10]});
    const Vec3 previous_up =
        normalize(Vec3{previous_view.m[1], previous_view.m[5], previous_view.m[9]});
    const Vec3 up = normalize(Vec3{view.m[1], view.m[5], view.m[9]});
    const auto angle_between = [](const Vec3& a, const Vec3& b) {
        return std::acos(clamp(dot(a, b), -1.0f, 1.0f)) * (180.0f / 3.14159265358979323846f);
    };
    const f32 forward_degrees = angle_between(previous_forward, forward);
    const f32 up_degrees = angle_between(previous_up, up);
    if (max_angle_degrees > 0.0f &&
        (forward_degrees > max_angle_degrees || up_degrees > max_angle_degrees)) {
        return true;
    }
    if (max_distance > 0.0f) {
        const Vec3 previous_eye = previous_view.inverse().transform_point(Vec3{});
        const Vec3 eye = view.inverse().transform_point(Vec3{});
        if (distance(previous_eye, eye) > max_distance) {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------------------------

SsrPass::SsrPass() = default;
SsrPass::~SsrPass() = default;

bool SsrPass::create(rhi::Device& device, const std::filesystem::path& trace_shader,
                     const std::filesystem::path& resolve_fragment_shader,
                     const std::filesystem::path& fullscreen_vertex_shader,
                     const std::filesystem::path& temporal_shader) {
    destroy();
    device_ = &device;
    if (!capabilities_allow_screen_space(device)) {
        return false;
    }

    const std::vector<u8> trace_code = read_binary_file(trace_shader);
    const std::vector<u8> resolve_code = read_binary_file(resolve_fragment_shader);
    const std::vector<u8> vertex_code = read_binary_file(fullscreen_vertex_shader);
    const std::vector<u8> temporal_code =
        temporal_shader.empty() ? std::vector<u8>{} : read_binary_file(temporal_shader);
    if (trace_code.empty() || resolve_code.empty() || vertex_code.empty() ||
        (!temporal_shader.empty() && temporal_code.empty())) {
        WHALE_LOG_ERROR("ssr", "failed to read SSR shaders ('{}', '{}', '{}', '{}')",
                      trace_shader.string(), resolve_fragment_shader.string(),
                      fullscreen_vertex_shader.string(), temporal_shader.string());
        return false;
    }

    // Rgba16Float storage images are not part of the core device capability probe (which only
    // checks RGBA8). Probe the actual format so an unsupported device degrades to "SSR off".
    rhi::TextureDesc probe_desc;
    probe_desc.width = 1;
    probe_desc.height = 1;
    probe_desc.format = rhi::TextureFormat::Rgba16Float;
    probe_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
    probe_desc.name = "ssr_storage_probe";
    std::unique_ptr<rhi::Texture> probe = device.create_texture(probe_desc);
    if (!probe) {
        WHALE_LOG_WARN("ssr", "Rgba16Float storage images unsupported; SSR disabled");
        return false;
    }
    probe.reset();

    static const rhi::DescriptorBinding trace_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {6, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},

        // the caller supplies none; `params5.x` then selects the linear march.
        {7, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        // Cone-path classification output and velocity sampler. Both are statically used but only
        // read/written when `params7.x` enables the opt-in cone trace.
        {8, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
        {9, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding resolve_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    static const rhi::DescriptorBinding temporal_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {6, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {7, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
        {8, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
    };
    trace_layout_ = device.create_descriptor_set_layout(trace_bindings);
    resolve_layout_ = device.create_descriptor_set_layout(resolve_bindings);
    if (!temporal_code.empty()) {
        temporal_layout_ = device.create_descriptor_set_layout(temporal_bindings);
    }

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

    rhi::SamplerDesc cube_desc;
    cube_desc.linear = true;
    cube_desc.repeat = false;
    cube_desc.mip_linear = true;
    cube_sampler_ = device.create_sampler(cube_desc);

    if (!trace_layout_ || !resolve_layout_ || !point_sampler_ || !linear_sampler_ ||
        !cube_sampler_ || (!temporal_code.empty() && !temporal_layout_)) {
        WHALE_LOG_ERROR("ssr", "failed to create SSR layouts/samplers");
        return false;
    }

    const rhi::DescriptorSetLayout* trace_layouts[] = {trace_layout_.get()};
    rhi::ComputePipelineDesc trace_pipeline_desc;
    trace_pipeline_desc.spirv = trace_code;
    trace_pipeline_desc.descriptor_layouts = trace_layouts;
    trace_pipeline_desc.name = "ssr-trace";
    trace_pipeline_ = device.create_compute_pipeline(trace_pipeline_desc);

    if (!temporal_code.empty()) {
        const rhi::DescriptorSetLayout* temporal_layouts[] = {temporal_layout_.get()};
        rhi::ComputePipelineDesc temporal_pipeline_desc;
        temporal_pipeline_desc.spirv = temporal_code;
        temporal_pipeline_desc.descriptor_layouts = temporal_layouts;
        temporal_pipeline_desc.name = "ssr-temporal";
        temporal_pipeline_ = device.create_compute_pipeline(temporal_pipeline_desc);
    }

    const rhi::DescriptorSetLayout* resolve_layouts[] = {resolve_layout_.get()};
    rhi::PipelineDesc resolve_desc;
    resolve_desc.vertex_spirv = vertex_code;
    resolve_desc.fragment_spirv = resolve_code;
    resolve_desc.descriptor_layouts = resolve_layouts;
    resolve_desc.vertex_stride = 0;
    resolve_desc.depth_test = false;
    resolve_desc.depth_write = false;
    resolve_desc.cull_back_faces = false;
    resolve_desc.use_swapchain_format = false;
    resolve_desc.color_format = rhi::TextureFormat::Rgba16Float;
    resolve_desc.depth_attachment = false;
    resolve_desc.color_attachment_count = 1;
    resolve_pipeline_ = device.create_pipeline(resolve_desc);
    if (!trace_pipeline_ || !resolve_pipeline_) {
        WHALE_LOG_ERROR("ssr", "failed to create SSR pipelines");
        return false;
    }

    rhi::TextureDesc cube_desc_value;
    cube_desc_value.width = 1;
    cube_desc_value.height = 1;
    cube_desc_value.format = rhi::TextureFormat::Rgba16Float;
    cube_desc_value.usage = rhi::TextureUsage::Sampled;
    cube_desc_value.is_cubemap = true;
    cube_desc_value.name = "ssr_empty_cube";
    empty_cube_ = device.create_texture(cube_desc_value);
    if (!empty_cube_) {
        WHALE_LOG_ERROR("ssr", "failed to create the SSR fallback placeholder cube");
        return false;
    }

    // Placeholder for the optional HZB storage buffer. The shader's Hi-Z branch is gated on
    // `params5.x`, but the binding is statically used, so it must always reference a buffer.
    const f32 empty_hzb[2] = {1.0f, 0.0f};
    empty_hzb_ = device.create_buffer(empty_hzb, sizeof(empty_hzb), rhi::BufferUsage::Storage);
    if (!empty_hzb_) {
        WHALE_LOG_ERROR("ssr", "failed to create the SSR HZB placeholder buffer");
        return false;
    }

    rhi::TextureDesc class_desc;
    class_desc.width = 1;
    class_desc.height = 1;
    class_desc.format = rhi::TextureFormat::Rgba8Unorm;
    class_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                       rhi::TextureUsage::TransferSrc;
    class_desc.name = "ssr_empty_classification";
    empty_class_ = device.create_texture(class_desc);
    if (!empty_class_) {
        WHALE_LOG_ERROR("ssr", "failed to create the SSR classification placeholder");
        return false;
    }

    rhi::TextureDesc velocity_desc;
    velocity_desc.width = 1;
    velocity_desc.height = 1;
    velocity_desc.format = rhi::TextureFormat::Rg16Float;
    velocity_desc.usage = rhi::TextureUsage::Sampled;
    velocity_desc.name = "ssr_empty_velocity";
    empty_velocity_ = device.create_texture(velocity_desc);
    if (!empty_velocity_) {
        WHALE_LOG_ERROR("ssr", "failed to create the SSR velocity placeholder");
        return false;
    }

    return valid();
}

void SsrPass::destroy() {
    destroy_history();
    for (auto& set : trace_sets_) {
        set.reset();
    }
    for (auto& buffer : trace_params_) {
        buffer.reset();
    }
    for (auto& set : temporal_sets_) {
        set.reset();
    }
    for (auto& buffer : temporal_params_) {
        buffer.reset();
    }
    for (auto& set : resolve_sets_) {
        set.reset();
    }
    for (auto& buffer : resolve_params_) {
        buffer.reset();
    }
    empty_hzb_.reset();
    empty_class_.reset();
    empty_velocity_.reset();
    empty_cube_.reset();
    cube_sampler_.reset();
    linear_sampler_.reset();
    point_sampler_.reset();
    resolve_pipeline_.reset();
    temporal_pipeline_.reset();
    trace_pipeline_.reset();
    resolve_layout_.reset();
    temporal_layout_.reset();
    trace_layout_.reset();
    device_ = nullptr;
    cone_active_ = false;
    trace_texture_ = nullptr;
    class_texture_ = nullptr;
    resolve_input_texture_ = nullptr;
}

void SsrPass::destroy_history() {
    for (auto& slot : history_) {
        slot.reset();
    }
    resolve_input_texture_ = nullptr;
    last_history_read_slot_ = 0;
    last_history_write_slot_ = 0;
    last_trace_jitter_ = {};
    history_width_ = 0;
    history_height_ = 0;
    first_frame_ = true;
    reset_pending_ = true;
    temporal_sample_index_ = 0;
}

const rhi::Texture* SsrPass::history_texture(u32 slot) const {
    return slot < kRing ? history_[slot].get() : nullptr;
}

bool SsrPass::create_history_textures(rhi::Device& device, u32 half_width, u32 half_height) {
    if (history_[0] != nullptr && history_width_ == half_width && history_height_ == half_height) {
        return true;
    }
    // A render-scale change can rebuild the graph without a swapchain recreate. Destroying the
    // sampled history while a previous submission still reads it would be a use-after-free, so
    // retire the in-flight work before replacing the ring.
    if (history_[0] != nullptr) {
        device.wait_idle();
    }
    destroy_history();
    history_width_ = half_width;
    history_height_ = half_height;

    const std::vector<u16> zeros(static_cast<usize>(half_width) * half_height * 4u, 0);
    for (u32 slot = 0; slot < kRing; ++slot) {
        rhi::TextureDesc desc;
        desc.width = half_width;
        desc.height = half_height;
        desc.format = rhi::TextureFormat::Rgba16Float;
        desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                     rhi::TextureUsage::TransferSrc | rhi::TextureUsage::TransferDst;
        desc.name = "ssr_history";
        history_[slot] = device.create_texture(desc);
        if (!history_[slot]) {
            WHALE_LOG_ERROR("ssr", "failed to allocate SSR history target {}", slot);
            destroy_history();
            return false;
        }
        // Vulkan permits uninitialised sampled contents, but a deterministic zero start keeps
        // validation and replay clean before the first accumulator dispatch writes every texel.
        if (!device.upload_texture(*history_[slot], zeros.data(), zeros.size() * sizeof(u16))) {
            WHALE_LOG_ERROR("ssr", "failed to clear the SSR history target {}", slot);
            destroy_history();
            return false;
        }
    }
    return true;
}

bool SsrPass::valid() const {
    return device_ != nullptr && trace_pipeline_ != nullptr && resolve_pipeline_ != nullptr &&
           trace_layout_ != nullptr && resolve_layout_ != nullptr && point_sampler_ != nullptr &&
           linear_sampler_ != nullptr && cube_sampler_ != nullptr && empty_cube_ != nullptr &&
           empty_hzb_ != nullptr && empty_class_ != nullptr && empty_velocity_ != nullptr &&
           (temporal_pipeline_ == nullptr || temporal_layout_ != nullptr);
}

TextureHandle SsrPass::add_to_graph(FrameGraph& graph, const SsrInputs& inputs,
                                    const ScreenSpaceView& view, const SsrSettings& settings) {
    if (!valid() || !settings.enabled) {
        return FrameGraph::kInvalid;
    }
    rhi::Texture* depth_texture = graph.texture(inputs.depth);
    rhi::Texture* scene_texture = graph.texture(inputs.scene_color);
    if (depth_texture == nullptr || scene_texture == nullptr) {
        WHALE_LOG_ERROR("ssr", "SSR requires depth and lit scene color");
        return FrameGraph::kInvalid;
    }
    rhi::Texture* normal_texture = graph.texture(inputs.normals);
    rhi::Texture* material_texture = graph.texture(inputs.material);
    rhi::Texture* fallback_texture = graph.texture(inputs.fallback_ibl);
    rhi::Texture* velocity_texture = graph.texture(inputs.velocity);

    width_ = depth_texture->width();
    height_ = depth_texture->height();
    view_ = view;
    view_.width = width_;
    view_.height = height_;
    settings_ = settings;
    // Keep the oracle and the shader on the same roughness cutoff.
    settings_.temporal.max_roughness = settings_.max_roughness;
    has_normals_ = normal_texture != nullptr;
    has_material_ = material_texture != nullptr;
    has_fallback_ = fallback_texture != nullptr;
    has_velocity_ = velocity_texture != nullptr;
    normals_encoded_ = inputs.normals_encoded;
    fallback_max_lod_ = inputs.fallback_max_lod;

    // The pyramid is optional and external to the graph. Validate its shape against this view so a
    // stale or mismatched buffer degrades to the linear march instead of reading out of bounds.
    // Opt-in only: AND the existing gate with the shared HZB decision. With the opt-in off
    // hzb_use_allowed() is true, so this line is the old expression byte for byte.
    has_hzb_ = inputs.hzb.valid() && settings_.hiz_enabled && hzb_use_allowed();
    hzb_buffer_ = has_hzb_ ? inputs.hzb.buffer : nullptr;
    hzb_frame_buffer_ = has_hzb_ ? inputs.hzb.frame_buffer : nullptr;
    hzb_frame_ready_ = has_hzb_ ? inputs.hzb.frame_ready : nullptr;
    hzb_layout_ = inputs.hzb.layout;
    if (has_hzb_) {
        const u32 expected_width = inputs.hzb.layout.half_mip0 ? half_extent(width_) : width_;
        const u32 expected_height = inputs.hzb.layout.half_mip0 ? half_extent(height_) : height_;
        if (inputs.hzb.layout.mip0_width != expected_width ||
            inputs.hzb.layout.mip0_height != expected_height ||
            inputs.hzb.layout.level_count !=
                hzb_level_count(inputs.hzb.layout.mip0_width, inputs.hzb.layout.mip0_height)) {
            WHALE_LOG_WARN("ssr",
                         "HZB layout {}x{} ({} levels) does not match the {}x{} depth target; "
                         "using the linear march",
                         inputs.hzb.layout.mip0_width, inputs.hzb.layout.mip0_height,
                         inputs.hzb.layout.level_count, width_, height_);
            has_hzb_ = false;
            hzb_buffer_ = nullptr;
            hzb_frame_ready_ = nullptr;
            hzb_layout_ = {};
        } else if (inputs.hzb.buffer->size() <
                   static_cast<u64>(ssr_hzb_level_offset(inputs.hzb.layout,
                                                         inputs.hzb.layout.level_count)) *
                       sizeof(f32) * 2u) {
            // A short buffer would read past the pyramid in the shader. Treat it as unavailable.
            WHALE_LOG_WARN("ssr", "HZB buffer is shorter than {} levels of {}x{}; using the linear march",
                         inputs.hzb.layout.level_count, inputs.hzb.layout.mip0_width,
                         inputs.hzb.layout.mip0_height);
            has_hzb_ = false;
            hzb_buffer_ = nullptr;
            hzb_frame_ready_ = nullptr;
            hzb_layout_ = {};
        } else {
            WHALE_LOG_INFO("ssr",
                         "Hi-Z trace: {} level(s), mip 0 {}x{} ({}) over {}x{} depth",
                         inputs.hzb.layout.level_count, inputs.hzb.layout.mip0_width,
                         inputs.hzb.layout.mip0_height,
                         inputs.hzb.layout.half_mip0 ? "half-res mip 0" : "full-res mip 0",
                         width_, height_);
        }
    }

    const u32 half_width = half_extent(width_);
    const u32 half_height = half_extent(height_);
    const bool temporal_active = settings_.temporal.enabled && has_velocity_ &&
                                 temporal_pipeline_ != nullptr;
    if (temporal_active != temporal_active_) {
        reset_pending_ = true;
        first_frame_ = true;
    }
    temporal_active_ = temporal_active;
    if (temporal_active_ && !create_history_textures(*device_, half_width, half_height)) {
        return FrameGraph::kInvalid;
    }

    rhi::TextureDesc trace_desc;
    trace_desc.width = half_width;
    trace_desc.height = half_height;
    trace_desc.format = rhi::TextureFormat::Rgba16Float;
    trace_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                       rhi::TextureUsage::TransferSrc;
    trace_desc.name = "ssr_trace";
    const TextureHandle trace = graph.create_texture(trace_desc);

    // Classification target: half resolution, one byte of enum per half pixel (the shader writes
    // the class of the 8x8 full-resolution tile containing that pixel). Only the opt-in cone path
    // allocates it; the default path keeps its target set unchanged.
    cone_active_ = settings_.cone_enabled;
    TextureHandle classification = FrameGraph::kInvalid;
    if (cone_active_) {
        rhi::TextureDesc class_desc;
        class_desc.width = half_width;
        class_desc.height = half_height;
        class_desc.format = rhi::TextureFormat::Rgba8Unorm;
        class_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                           rhi::TextureUsage::TransferSrc;
        class_desc.name = "ssr_tile_class";
        classification = graph.create_texture(class_desc);
        if (classification == FrameGraph::kInvalid) {
            WHALE_LOG_ERROR("ssr", "failed to allocate the SSR classification target");
            return FrameGraph::kInvalid;
        }
    }
    rhi::Texture* classification_texture =
        cone_active_ ? graph.texture(classification) : nullptr;
    class_texture_ = classification_texture;

    rhi::TextureDesc accum_desc;
    accum_desc.width = half_width;
    accum_desc.height = half_height;
    accum_desc.format = rhi::TextureFormat::Rgba16Float;
    accum_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                       rhi::TextureUsage::TransferSrc;
    accum_desc.name = "ssr_history_accum";
    const TextureHandle accumulated =
        temporal_active_ ? graph.create_texture(accum_desc) : FrameGraph::kInvalid;

    rhi::TextureDesc resolve_desc;
    resolve_desc.width = width_;
    resolve_desc.height = height_;
    resolve_desc.format = rhi::TextureFormat::Rgba16Float;
    resolve_desc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                         rhi::TextureUsage::TransferSrc;
    resolve_desc.name = "ssr_reflection";
    const TextureHandle resolved = graph.create_texture(resolve_desc);
    if (trace == FrameGraph::kInvalid || resolved == FrameGraph::kInvalid ||
        (temporal_active_ && accumulated == FrameGraph::kInvalid)) {
        WHALE_LOG_ERROR("ssr", "failed to allocate the SSR targets");
        return FrameGraph::kInvalid;
    }
    rhi::Texture* trace_texture = graph.texture(trace);
    rhi::Texture* accumulated_texture =
        temporal_active_ ? graph.texture(accumulated) : trace_texture;
    if (trace_texture == nullptr || accumulated_texture == nullptr) {
        return FrameGraph::kInvalid;
    }
    trace_texture_ = trace_texture;
    resolve_input_texture_ = accumulated_texture;
    for (u32 slot = 0; slot < kRing; ++slot) {
        trace_params_[slot] =
            device_->create_buffer(nullptr, sizeof(SsrParamsBlock), rhi::BufferUsage::Uniform);
        trace_sets_[slot] = device_->create_descriptor_set(*trace_layout_);
        resolve_params_[slot] =
            device_->create_buffer(nullptr, sizeof(SsrResolveParamsBlock), rhi::BufferUsage::Uniform);
        resolve_sets_[slot] = device_->create_descriptor_set(*resolve_layout_);
        if (!trace_params_[slot] || !trace_sets_[slot] || !resolve_params_[slot] ||
            !resolve_sets_[slot]) {
            WHALE_LOG_ERROR("ssr", "failed to allocate SSR parameters");
            return FrameGraph::kInvalid;
        }
        trace_sets_[slot]->write_uniform_buffer(0, *trace_params_[slot], sizeof(SsrParamsBlock));
        trace_sets_[slot]->write_combined_image_sampler(1, *depth_texture, *point_sampler_);
        trace_sets_[slot]->write_combined_image_sampler(
            2, normal_texture != nullptr ? *normal_texture : *depth_texture, *point_sampler_);
        trace_sets_[slot]->write_combined_image_sampler(
            3, material_texture != nullptr ? *material_texture : *depth_texture, *point_sampler_);
        trace_sets_[slot]->write_combined_image_sampler(4, *scene_texture, *linear_sampler_);
        trace_sets_[slot]->write_combined_image_sampler(
            5, fallback_texture != nullptr ? *fallback_texture : *empty_cube_, *cube_sampler_);
        trace_sets_[slot]->write_storage_image(6, *trace_texture);
        trace_sets_[slot]->write_storage_buffer(
            7, has_hzb_ ? *hzb_buffer_ : *empty_hzb_);
        trace_sets_[slot]->write_storage_image(
            8, classification_texture != nullptr ? *classification_texture : *empty_class_);
        trace_sets_[slot]->write_combined_image_sampler(
            9, velocity_texture != nullptr ? *velocity_texture : *empty_velocity_, *point_sampler_);

        if (temporal_active_) {
            temporal_params_[slot] = device_->create_buffer(
                nullptr, sizeof(SsrTemporalParamsBlock), rhi::BufferUsage::Uniform);
            temporal_sets_[slot] = device_->create_descriptor_set(*temporal_layout_);
            if (!temporal_params_[slot] || !temporal_sets_[slot]) {
                WHALE_LOG_ERROR("ssr", "failed to allocate SSR temporal parameters");
                return FrameGraph::kInvalid;
            }
            temporal_sets_[slot]->write_uniform_buffer(0, *temporal_params_[slot],
                                                       sizeof(SsrTemporalParamsBlock));
            temporal_sets_[slot]->write_combined_image_sampler(1, *trace_texture, *point_sampler_);
            temporal_sets_[slot]->write_combined_image_sampler(2, *history_[slot],
                                                              *point_sampler_);
            temporal_sets_[slot]->write_combined_image_sampler(3, *depth_texture, *point_sampler_);
            temporal_sets_[slot]->write_combined_image_sampler(4, *velocity_texture, *point_sampler_);
            temporal_sets_[slot]->write_combined_image_sampler(
                5, normal_texture != nullptr ? *normal_texture : *depth_texture, *point_sampler_);
            temporal_sets_[slot]->write_combined_image_sampler(
                6, material_texture != nullptr ? *material_texture : *depth_texture,
                *point_sampler_);
            temporal_sets_[slot]->write_storage_image(7, *accumulated_texture);
            temporal_sets_[slot]->write_storage_image(8, *history_[(slot + 1u) % kRing]);
        }

        resolve_sets_[slot]->write_uniform_buffer(0, *resolve_params_[slot],
                                                  sizeof(SsrResolveParamsBlock));
        resolve_sets_[slot]->write_combined_image_sampler(
            1, temporal_active_ ? *accumulated_texture : *trace_texture, *linear_sampler_);
        resolve_sets_[slot]->write_combined_image_sampler(2, *depth_texture, *point_sampler_);
    }

    std::vector<TextureHandle> reads;
    reads.push_back(inputs.depth);
    reads.push_back(inputs.scene_color);
    if (inputs.normals != FrameGraph::kInvalid) {
        reads.push_back(inputs.normals);
    }
    if (inputs.material != FrameGraph::kInvalid) {
        reads.push_back(inputs.material);
    }
    if (inputs.fallback_ibl != FrameGraph::kInvalid) {
        reads.push_back(inputs.fallback_ibl);
    }
    if (cone_active_ && inputs.velocity != FrameGraph::kInvalid) {
        reads.push_back(inputs.velocity);
    }
    std::vector<TextureHandle> trace_write;
    trace_write.push_back(trace);
    if (cone_active_) {
        trace_write.push_back(classification);
    }
    graph.add_compute_pass(
        "ssr.trace", reads, trace_write,
        [this](rhi::CommandList& commands) { record_trace(commands, device_->frame_index()); });

    if (temporal_active_) {
        std::vector<TextureHandle> temporal_reads;
        temporal_reads.push_back(trace);
        temporal_reads.push_back(inputs.depth);
        temporal_reads.push_back(inputs.velocity);
        if (inputs.normals != FrameGraph::kInvalid) {
            temporal_reads.push_back(inputs.normals);
        }
        if (inputs.material != FrameGraph::kInvalid) {
            temporal_reads.push_back(inputs.material);
        }
        const TextureHandle temporal_write[] = {accumulated};
        graph.add_compute_pass(
            "ssr.temporal", temporal_reads, temporal_write,
            [this](rhi::CommandList& commands) { record_temporal(commands, device_->frame_index()); });
    }

    FrameGraph::RasterTargets targets;
    targets.color = resolved;
    targets.load_color = false;
    targets.clear = {0.0f, 0.0f, 0.0f, 0.0f};
    graph.add_raster_pass("ssr.resolve", targets,
                          [this](rhi::CommandList& commands) {
                              record_resolve(commands, device_->frame_index());
                          });
    graph.add_read("ssr.resolve", temporal_active_ ? accumulated : trace);
    graph.add_read("ssr.resolve", inputs.depth);

    return resolved;
}


void SsrPass::record_trace(rhi::CommandList& commands, u64 frame_index) {
    const u32 slot = ssr_history_slots(frame_index).read;
    if (!trace_pipeline_ || !trace_sets_[slot] || !trace_params_[slot]) {
        return;
    }

    const bool camera_cut =
        !first_frame_ &&
        ssr_camera_cut(previous_view_.view, view_.view,
                       settings_.temporal.cut_angle_degrees,
                       settings_.temporal.cut_distance);
    frame_reset_ = !temporal_active_ || reset_pending_ || first_frame_ ||
                   settings_.temporal.reset || camera_cut;
    if (frame_reset_) {
        temporal_sample_index_ = 0;
    }
    const Vec2 jitter = temporal_active_ ? ssr_temporal_jitter(temporal_sample_index_) : Vec2{};
    last_trace_jitter_ = jitter;
    if (temporal_active_) {
        ++temporal_sample_index_;
    }
    reset_pending_ = false;
    first_frame_ = false;
    previous_view_ = view_;

    const rhi::Buffer* hzb = has_hzb_ ? hzb_buffer_ : nullptr;
    if (has_hzb_ && hzb_frame_buffer_) {
        hzb = hzb_frame_buffer_(frame_index);
    }
    // A failed or missing build must force the linear path for this frame. `has_hzb_` only says a
    // valid layout was bound at graph-build time; the producer reports per frame. When it says no,
    // params5.x stays 0 and the stale ring slot is neither bound nor barriered.
    const bool frame_ready = hzb_frame_ready_ ? hzb_frame_ready_(frame_index) : true;
    const bool hzb_active =
        ssr_hzb_trace_active(has_hzb_, frame_ready, hzb != nullptr);
    last_trace_hzb_active_ = hzb_active;

    SsrParamsBlock params{};
    params.view = view_.view;
    params.projection = view_.projection;
    params.inverse_projection = view_.inverse_projection();
    params.viewport = Vec4(static_cast<f32>(width_), static_cast<f32>(height_),
                           static_cast<f32>(half_extent(width_)), static_cast<f32>(half_extent(height_)));
    params.params0 = Vec4(settings_.max_distance, settings_.thickness, settings_.max_roughness,
                          settings_.material_roughness);
    params.params1 = Vec4(settings_.intensity, settings_.edge_fade, settings_.distance_fade,
                          fallback_max_lod_);
    params.params2 = Vec4(static_cast<f32>(settings_.steps), static_cast<f32>(settings_.refine_steps),
                          view_.near_plane, view_.far_plane);
    params.params3 = Vec4(has_normals_ ? 1.0f : 0.0f, has_material_ ? 1.0f : 0.0f,
                          has_fallback_ ? 1.0f : 0.0f, normals_encoded_ ? 1.0f : 0.0f);
    params.params4 = Vec4(jitter.x, jitter.y, static_cast<f32>(temporal_sample_index_),
                          temporal_active_ ? 1.0f : 0.0f);
    params.params5 = Vec4(hzb_active ? 1.0f : 0.0f, static_cast<f32>(hzb_layout_.mip0_width),
                          static_cast<f32>(hzb_layout_.mip0_height),
                          static_cast<f32>(hzb_layout_.level_count));
    params.params6 = Vec4(hzb_layout_.half_mip0 ? 1.0f : 0.0f,
                          static_cast<f32>(settings_.hiz_start_level),
                          static_cast<f32>(ssr_hiz_cell_budget(settings_.hiz_max_cells)),
                          0.0f);
    params.params7 = Vec4(cone_active_ ? 1.0f : 0.0f, static_cast<f32>(kSsrTileSize),
                          settings_.cone_base_radius, settings_.cone_roughness_radius);
    params.params8 = Vec4(settings_.cone_distance_radius, settings_.cone_thickness_scale,
                          settings_.cone_planar_step_scale, settings_.cone_planar_depth_range);
    params.params9 = Vec4(settings_.cone_planar_normal_coherence, settings_.cone_sky_fraction,
                          settings_.cone_planar_max_velocity, has_velocity_ ? 1.0f : 0.0f);
    (void)trace_params_[slot]->write(&params, sizeof(params));

    // The pyramid lives outside the FrameGraph. Its producer ended with a compute barrier; make
    // the consumer side explicit so validation sees a real ShaderWrite -> ShaderRead dependency.
    if (hzb_active) {
        // A cached graph binds binding 7 once, but the producer writes a different ring slot each
        // frame. Rebind this frame's set to the frame's slot before dispatch (the slot was last
        // used kRing submissions ago, so no in-flight set is mutated).
        trace_sets_[slot]->write_storage_buffer(7, *hzb);
        commands.buffer_barrier(*hzb, rhi::BufferAccess::ShaderWrite,
                                rhi::BufferAccess::ShaderRead);
    }

    // The 1x1 cube placeholder is bound to satisfy binding 5 even when `has_fallback_` is false and
    // the shader returns before sampling it. Validation still requires the descriptor's image to be
    // in ShaderRead, so move it out of UNDEFINED once (later frames are a no-op transition).
    if (!has_fallback_ && empty_cube_ != nullptr) {
        commands.transition(*empty_cube_, rhi::TextureLayout::ShaderRead);
    }
    // The classification storage image and velocity sampler are statically used bindings. On the
    // default path they point at 1x1 placeholders that are never read/written but still need a
    // legal layout in the descriptor.
    if (!cone_active_ && empty_class_ != nullptr) {
        commands.transition(*empty_class_, rhi::TextureLayout::General);
    }
    if (!has_velocity_ && empty_velocity_ != nullptr) {
        commands.transition(*empty_velocity_, rhi::TextureLayout::ShaderRead);
    }

    commands.bind_compute_pipeline(*trace_pipeline_);
    commands.bind_compute_descriptor_set(0, *trace_sets_[slot]);
    commands.dispatch(group_count(half_extent(width_)), group_count(half_extent(height_)));
}

void SsrPass::record_temporal(rhi::CommandList& commands, u64 frame_index) {
    const SsrHistorySlots slots = ssr_history_slots(frame_index);
    const u32 slot = slots.read;
    if (!temporal_active_ || !temporal_pipeline_ || !temporal_sets_[slot] ||
        !temporal_params_[slot]) {
        return;
    }
    const u32 write_slot = slots.write;
    if (history_[slot] == nullptr || history_[write_slot] == nullptr) {
        return;
    }
    last_history_read_slot_ = slot;
    last_history_write_slot_ = write_slot;

    SsrTemporalParamsBlock params{};
    params.viewport = Vec4(static_cast<f32>(width_), static_cast<f32>(height_),
                           static_cast<f32>(half_extent(width_)), static_cast<f32>(half_extent(height_)));
    params.params0 = Vec4(settings_.temporal.history_alpha, settings_.temporal.clamp_scale,
                          settings_.temporal.depth_rejection, settings_.temporal.normal_rejection);
    params.params1 = Vec4(settings_.temporal.roughness_rejection, settings_.temporal.max_velocity,
                          frame_reset_ ? 1.0f : 0.0f, settings_.temporal.roughness_boost);
    params.params2 = Vec4(view_.near_plane, view_.far_plane, has_normals_ ? 1.0f : 0.0f,
                          has_material_ ? 1.0f : 0.0f);
    params.params3 = Vec4(settings_.temporal.max_roughness, settings_.material_roughness,
                          normals_encoded_ ? 1.0f : 0.0f, 0.0f);
    (void)temporal_params_[slot]->write(&params, sizeof(params));

    // The read slot is a real barrier: its producer left it in GENERAL, and this is the consuming
    // frame. Leave the write slot in GENERAL so the next frame's read transition is also a real
    // barrier instead of a no-op that relies on submission order alone.
    commands.transition(*history_[slot], rhi::TextureLayout::ShaderRead);
    commands.transition(*history_[write_slot], rhi::TextureLayout::General);
    commands.bind_compute_pipeline(*temporal_pipeline_);
    commands.bind_compute_descriptor_set(0, *temporal_sets_[slot]);
    commands.dispatch(group_count(half_extent(width_)), group_count(half_extent(height_)));
}

void SsrPass::record_resolve(rhi::CommandList& commands, u64 frame_index) {
    const u32 slot = static_cast<u32>(frame_index % kRing);
    if (!resolve_pipeline_ || !resolve_sets_[slot] || !resolve_params_[slot]) {
        return;
    }

    SsrResolveParamsBlock params{};
    params.viewport = Vec4(static_cast<f32>(width_), static_cast<f32>(height_),
                           static_cast<f32>(half_extent(width_)), static_cast<f32>(half_extent(height_)));
    params.params0 = Vec4(settings_.resolve_depth_threshold, view_.near_plane, view_.far_plane, 0.0f);
    (void)resolve_params_[slot]->write(&params, sizeof(params));

    commands.bind_pipeline(*resolve_pipeline_);
    commands.bind_descriptor_set(0, *resolve_sets_[slot]);
    // Negative viewport: this pass samples the scene textures with the same top-left UV origin
    // as the outline pass and the compute passes.
    commands.set_viewport(0.0f, static_cast<f32>(height_), static_cast<f32>(width_),
                          -static_cast<f32>(height_));
    commands.set_scissor(0, 0, width_, height_);
    commands.draw(3);
}

} // namespace whale::renderer
