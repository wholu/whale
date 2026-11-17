#include "whale/renderer/CloudShadowFilterPass.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <utility>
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

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
 *error = std::move(message);
    }
}

// std140 size of `vec4 sizes;` in cloud_shadow_filter.comp.
constexpr u64 kSpatialUniformSize = sizeof(whale::Vec4);
// std140 size of the 2 matrices + 6 vec4s in cloud_shadow_temporal.comp. The v2 fields are
// additive; the original 3-word block is unchanged at the front of the struct.
constexpr u64 kTemporalUniformSize = sizeof(whale::Mat4) * 2 + sizeof(whale::Vec4) * 6;

// Must stay identical to the uniform block in cloud_shadow_temporal.comp.
struct CloudShadowTemporalUniforms {
    whale::Mat4 current_clip_to_world;
    whale::Mat4 previous_world_to_clip;
    whale::Vec4 params; // x resolution, y new-frame weight, z valid history, w v2 enable
    whale::Vec4 prev_light_position;  // xyz light position (m)
    whale::Vec4 prev_light_direction; // xyz travel direction
    whale::Vec4 curr_light_position;  // xyz light position (m)
    whale::Vec4 curr_light_direction; // xyz travel direction
    whale::Vec4 validity; // x anchor moved, y rotation cut cos, z anchor epsilon (m^2), w new data
};
static_assert(sizeof(CloudShadowTemporalUniforms) ==
                  sizeof(whale::Mat4) * 2 + sizeof(whale::Vec4) * 6,
              "the temporal uniform block must match the shader");

rhi::TextureDesc make_rgba16f(u32 resolution, const char* name) {
    rhi::TextureDesc desc;
    desc.width = resolution;
    desc.height = resolution;
    desc.format = rhi::TextureFormat::Rgba16Float;
    desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
    desc.name = name;
    return desc;
}

} // namespace

CloudShadowFilterPass::CloudShadowFilterPass() = default;
CloudShadowFilterPass::~CloudShadowFilterPass() = default;

void CloudShadowFilterPass::destroy() {
    for (TemporalSlot& slot : temporal_) {
        slot.set.reset();
        slot.uniforms.reset();
        slot.output.reset();
        slot.history.reset();
        slot.has_content = false;
    }
    for (auto& set : spatial_sets_) {
        set.reset();
    }
    for (auto& set : spatial_input_sets_) {
        set.reset();
    }
    for (auto& buffer : spatial_uniforms_) {
        buffer.reset();
    }
    for (auto& target : spatial_targets_) {
        target.reset();
    }
    spatial_resolutions_ = {};
    temporal_pipeline_.reset();
    spatial_pipeline_.reset();
    temporal_layout_.reset();
    spatial_layout_.reset();
    map_sampler_.reset();
    source_ = nullptr;
    resolution_ = 0;
    frames_in_flight_ = 0;
    settings_ = {};
}

bool CloudShadowFilterPass::create_stage_resources(rhi::Device& device, u32 resolution,
                                                   std::string* error) {
 // Spatial chain targets: iteration i reads the previous resolution and writes half of it, the
 // same halving the reference does inside FilterTracedCloudTexture
 // (VolumetricCloudRendering.cpp:1924-1928).
    spatial_targets_ = {};
    spatial_resolutions_ = {};
    u32 current = resolution;
    for (u32 iteration = 0; iteration < settings_.spatial_iterations; ++iteration) {
        if (current < 2) {
            break;
        }
        const u32 halved = current / 2;
        auto target = device.create_texture(make_rgba16f(halved, "cloud_shadow_filtered"));
        if (!target) {
            set_error(error, "failed to allocate a cloud shadow filter target");
            return false;
        }
        spatial_targets_[iteration] = std::move(target);
        spatial_resolutions_[iteration] = halved;
        current = halved;
    }

 // Per-slot temporal resources come first: the spatial chain's first iteration reads the
 // temporal output when that stage runs, so the slots must exist before the spatial sets.
    const u32 frames = std::min(device.frames_in_flight(), kFramesInFlight);
    for (u32 frame = 0; frame < frames; ++frame) {
        TemporalSlot& slot = temporal_[frame];
        slot.has_content = false;
 // TransferSrc/TransferDst: the temporal output is copied into the history after the
 // dispatch, which keeps the descriptors stable and avoids a mid-frame rebind.
        rhi::TextureDesc desc = make_rgba16f(resolution, "cloud_shadow_history");
        desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                     rhi::TextureUsage::TransferSrc | rhi::TextureUsage::TransferDst;
        slot.history = device.create_texture(desc);
        slot.output = device.create_texture(desc);
        slot.uniforms = device.create_buffer(nullptr, kTemporalUniformSize,
                                             rhi::BufferUsage::Uniform);
        slot.set = device.create_descriptor_set(*temporal_layout_);
        if (!slot.history || !slot.output || !slot.uniforms || !slot.set) {
            set_error(error, "failed to create the cloud shadow temporal resources");
            return false;
        }
 // Bindings are stable for the lifetime of the pass: the slot's history and output. Only
 // the uniform block's contents change per frame, and binding 1 (this frame's trace) is
 // written once in set_source(). No descriptor is ever rewritten while a submission may
 // still read it, which is what vkUpdateDescriptorSets requires.
        slot.set->write_uniform_buffer(0, *slot.uniforms, kTemporalUniformSize);
        slot.set->write_storage_image(3, *slot.output);
        if (temporal_active()) {
            slot.set->write_combined_image_sampler(2, *slot.history, *map_sampler_);
        }
    }

 // Iteration 0 reads a per-slot source when the temporal stage runs, so it owns one descriptor
 // set per frame slot; later iterations read the shared previous target and keep a single set.
    const bool has_input_stage = spatial_resolutions_[0] != 0;
    if (has_input_stage) {
        for (u32 frame = 0; frame < frames; ++frame) {
            spatial_input_sets_[frame] = device.create_descriptor_set(*spatial_layout_);
            if (!spatial_input_sets_[frame]) {
                set_error(error, "failed to create the cloud shadow filter descriptors");
                return false;
            }
            spatial_input_sets_[frame]->write_storage_image(2, *spatial_targets_[0]);
            if (temporal_active()) {
                spatial_input_sets_[frame]->write_combined_image_sampler(
                    1, *temporal_[frame].output, *map_sampler_);
            }
        }
    }
    for (u32 iteration = 1; iteration < settings_.spatial_iterations; ++iteration) {
        if (spatial_resolutions_[iteration] == 0) {
            continue;
        }
        spatial_sets_[iteration] = device.create_descriptor_set(*spatial_layout_);
        if (!spatial_sets_[iteration]) {
            set_error(error, "failed to create the cloud shadow filter descriptors");
            return false;
        }
        spatial_sets_[iteration]->write_combined_image_sampler(
            1, *spatial_targets_[iteration - 1], *map_sampler_);
        spatial_sets_[iteration]->write_storage_image(2, *spatial_targets_[iteration]);
    }

    for (u32 iteration = 0; iteration < settings_.spatial_iterations; ++iteration) {
        if (spatial_resolutions_[iteration] == 0) {
            continue;
        }
        spatial_uniforms_[iteration] = device.create_buffer(nullptr, kSpatialUniformSize,
                                                            rhi::BufferUsage::Uniform);
        if (!spatial_uniforms_[iteration]) {
            set_error(error, "failed to create the cloud shadow filter uniforms");
            return false;
        }
        const Vec4 sizes{static_cast<f32>(spatial_resolutions_[iteration] * 2),
                         static_cast<f32>(spatial_resolutions_[iteration]), 0.0f, 0.0f};
        spatial_uniforms_[iteration]->write(&sizes, sizeof(sizes));
        if (iteration == 0) {
            for (u32 frame = 0; frame < frames; ++frame) {
                spatial_input_sets_[frame]->write_uniform_buffer(0, *spatial_uniforms_[0],
                                                                 kSpatialUniformSize);
            }
        } else {
            spatial_sets_[iteration]->write_uniform_buffer(0, *spatial_uniforms_[iteration],
                                                           kSpatialUniformSize);
        }
    }
    return true;
}

void CloudShadowFilterPass::release_stage_resources() {
    for (TemporalSlot& slot : temporal_) {
        slot.set.reset();
        slot.uniforms.reset();
        slot.output.reset();
        slot.history.reset();
        slot.has_content = false;
    }
    for (auto& set : spatial_sets_) {
        set.reset();
    }
    for (auto& set : spatial_input_sets_) {
        set.reset();
    }
    for (auto& buffer : spatial_uniforms_) {
        buffer.reset();
    }
    for (auto& target : spatial_targets_) {
        target.reset();
    }
    spatial_resolutions_ = {};
}

bool CloudShadowFilterPass::create(rhi::Device& device, const std::filesystem::path& shader_directory,
                                   u32 resolution, const CloudShadowFilterSettings& settings,
                                   std::string* error) {
    destroy();
    if (resolution == 0) {
        set_error(error, "the cloud shadow trace resolution is zero");
        return false;
    }
    if (!device.capabilities().compute) {
        set_error(error, "compute shaders are unavailable");
        return false;
    }
    if (!device.texture_format_supported(rhi::TextureFormat::Rgba16Float)) {
        set_error(error, "RGBA16F storage images are unavailable");
        return false;
    }
    settings_ = settings;
    settings_.spatial_iterations =
        std::clamp(settings_.spatial_iterations, 0u, kMaxSpatialIterations);
    settings_.temporal_new_frame_weight =
        std::clamp(settings_.temporal_new_frame_weight, 0.0f, 1.0f);
 // v2 opt-in settings are additive; non-finite values fall back to the re-derived defaults and
 // a negative anchor epsilon would make every frame look "moved".
    if (!std::isfinite(settings_.temporal_rotation_cut_cos)) {
        settings_.temporal_rotation_cut_cos = kCloudShadowRotationCutCos;
    }
    settings_.temporal_rotation_cut_cos =
        std::clamp(settings_.temporal_rotation_cut_cos, -1.0f, 1.0f);
    if (!std::isfinite(settings_.temporal_anchor_epsilon_m2)) {
        settings_.temporal_anchor_epsilon_m2 = kCloudShadowAnchorEpsilonM2;
    }
    settings_.temporal_anchor_epsilon_m2 =
        std::max(0.0f, settings_.temporal_anchor_epsilon_m2);
    resolution_ = resolution;

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    map_sampler_ = device.create_sampler(sampler_desc);
    if (!map_sampler_) {
        set_error(error, "failed to create the cloud shadow filter sampler");
        destroy();
        return false;
    }

    static const rhi::DescriptorBinding spatial_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
    };
    spatial_layout_ = device.create_descriptor_set_layout(spatial_bindings);
    if (!spatial_layout_) {
        set_error(error, "failed to create the cloud shadow spatial filter layout");
        destroy();
        return false;
    }
    {
        const std::vector<u8> code =
            read_binary_file(shader_directory / "cloud_shadow_filter.comp.spv");
        if (code.empty()) {
            set_error(error, "failed to read the cloud shadow filter shader");
            destroy();
            return false;
        }
        const rhi::DescriptorSetLayout* layouts[] = {spatial_layout_.get()};
        rhi::ComputePipelineDesc desc;
        desc.spirv = code;
        desc.descriptor_layouts = layouts;
        desc.name = "cloud-shadow-spatial-filter";
        spatial_pipeline_ = device.create_compute_pipeline(desc);
        if (!spatial_pipeline_) {
            set_error(error, "failed to create the cloud shadow spatial filter pipeline");
            destroy();
            return false;
        }
    }

 // The temporal stage is optional: a missing shader or a failed pipeline disables it, exactly
 // like the reference's disabled default (NewFrameWeight == 1.0, VolumetricCloudRendering.cpp:215-218).
    static const rhi::DescriptorBinding temporal_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
    };
    temporal_layout_ = device.create_descriptor_set_layout(temporal_bindings);
    if (!temporal_layout_) {
        WHALE_LOG_WARN("cloud-shadow", "temporal filter layout failed; the stage stays disabled");
        settings_.temporal_new_frame_weight = 1.0f;
    } else {
        const std::vector<u8> code =
            read_binary_file(shader_directory / "cloud_shadow_temporal.comp.spv");
        if (code.empty()) {
            WHALE_LOG_WARN("cloud-shadow", "temporal filter shader missing; the stage stays disabled");
            settings_.temporal_new_frame_weight = 1.0f;
        } else {
            const rhi::DescriptorSetLayout* layouts[] = {temporal_layout_.get()};
            rhi::ComputePipelineDesc desc;
            desc.spirv = code;
            desc.descriptor_layouts = layouts;
            desc.name = "cloud-shadow-temporal-filter";
            temporal_pipeline_ = device.create_compute_pipeline(desc);
            if (!temporal_pipeline_) {
                WHALE_LOG_WARN("cloud-shadow",
                             "temporal filter pipeline failed; the stage stays disabled");
                settings_.temporal_new_frame_weight = 1.0f;
            }
        }
    }

    frames_in_flight_ = std::min(device.frames_in_flight(), kFramesInFlight);
 // the reference always runs the spatial stages after the temporal pass, and a temporal blend with no
 // spatial stage would leave the receiver binding a per-frame output texture. Forcing one
 // iteration keeps the receiver's binding stable and mirrors the reference's "temporal, then spatial"
 // ordering (VolumetricCloudRendering.cpp:2055-2066).
    if (settings_.temporal_enabled() && settings_.spatial_iterations == 0) {
        settings_.spatial_iterations = 1;
    }
    if (!create_stage_resources(device, resolution, error)) {
        destroy();
        return false;
    }
    return true;
}

bool CloudShadowFilterPass::resize(rhi::Device& device, u32 resolution, std::string* error) {
    if (resolution == 0) {
        set_error(error, "the cloud shadow trace resolution is zero");
        return false;
    }
    if (resolution == resolution_ && valid()) {
        return true;
    }
    release_stage_resources();
    resolution_ = resolution;
    if (!create_stage_resources(device, resolution, error)) {
        return false;
    }
    return true;
}

void CloudShadowFilterPass::set_source(rhi::Device& device, rhi::Texture* trace_map) {
    (void)device;
    const bool changed = source_ != trace_map;
    source_ = trace_map;
    if (!valid() || trace_map == nullptr) {
        return;
    }
 // Only (re)bind the trace map where it is the source: the temporal stage's binding 1 and the
 // spatial iteration-0 sets when the temporal stage is off. This runs once per allocation, not
 // per frame, so no descriptor is updated while a submission may still use it.
    if (changed || !bound_) {
        const u32 frames = std::min(device.frames_in_flight(), kFramesInFlight);
        for (u32 frame = 0; frame < frames; ++frame) {
            if (temporal_[frame].set) {
                temporal_[frame].set->write_combined_image_sampler(1, *trace_map, *map_sampler_);
            }
            if (spatial_input_sets_[frame] && !temporal_active()) {
                spatial_input_sets_[frame]->write_combined_image_sampler(1, *trace_map,
 *map_sampler_);
            }
        }
        bound_ = true;
    }
}

rhi::Texture* CloudShadowFilterPass::output() {
 // The last spatial target is the receiver's map whenever a spatial iteration runs. When the
 // filter is off the raw trace map is the answer, which keeps the feature-off frame identical.
    if (!valid() || settings_.spatial_iterations == 0) {
        return source_;
    }
    for (u32 iteration = kMaxSpatialIterations; iteration-- > 0;) {
        if (spatial_resolutions_[iteration] != 0) {
            return spatial_targets_[iteration].get();
        }
    }
    return source_;
}

bool CloudShadowFilterPass::active() const {
    return valid() && (settings_.spatial_iterations > 0 || temporal_active());
}

bool CloudShadowFilterPass::temporal_active() const {
    return valid() && temporal_pipeline_ != nullptr && settings_.temporal_enabled() &&
           frames_in_flight_ > 0;
}

u32 CloudShadowFilterPass::output_resolution() const {
    if (!valid() || settings_.spatial_iterations == 0) {
        return resolution_;
    }
    for (u32 iteration = kMaxSpatialIterations; iteration-- > 0;) {
        if (spatial_resolutions_[iteration] != 0) {
            return spatial_resolutions_[iteration];
        }
    }
    return resolution_;
}

void CloudShadowFilterPass::update(u32 frame, const CloudShadowFilterParams& params) {
    if (!valid() || frames_in_flight_ == 0) {
        return;
    }
    const u32 slot = frame % kFramesInFlight;
    if (!temporal_active() || temporal_[slot].set == nullptr) {
        return;
    }
 // A first frame or a light-rotation cut writes the current trace through, which the shader
 // decides on `params.z`; the matrices are then irrelevant, but a zeroed block keeps the
 // descriptors valid. Only the block contents are written here, never a descriptor.
    const CloudShadowFrame* current = params.frame;
    const CloudShadowFrame* previous = params.previous_frame;
    const bool rt_valid_history = params.has_history && temporal_[slot].has_content &&
                                  previous != nullptr && current != nullptr;
    const bool v2 = settings_.temporal_validity_enabled;
    const f32 weight =
        std::clamp(params.new_frame_weight, 0.0f, settings_.temporal_new_frame_weight);
    CloudShadowTemporalUniforms uniforms{};
 // params.z is RT history valid when v1; in v2 it becomes RT valid AND no rotation cut.
 // params.w is the additive v2 enable flag; v1 leaves it 0 so the shader runs the old path.
    uniforms.params = Vec4(static_cast<f32>(resolution_), weight,
                           rt_valid_history ? 1.0f : 0.0f, v2 ? 1.0f : 0.0f);
    uniforms.validity = Vec4(0.0f, settings_.temporal_rotation_cut_cos,
                             settings_.temporal_anchor_epsilon_m2,
                             params.has_new_data ? 1.0f : 0.0f);
    if (rt_valid_history) {
        uniforms.current_clip_to_world = current->light_clip_to_world;
        uniforms.previous_world_to_clip = previous->world_to_light_clip;
        if (v2) {
            const bool rotation_cut = cloud_shadow_rotation_cut(
                previous->light_direction, current->light_direction,
                settings_.temporal_rotation_cut_cos);
            const bool anchor_moved = cloud_shadow_anchor_moved(
                previous->look_at_m, current->look_at_m,
                settings_.temporal_anchor_epsilon_m2);
            uniforms.params.z = rotation_cut ? 0.0f : 1.0f;
            uniforms.validity.x = anchor_moved ? 1.0f : 0.0f;
            uniforms.prev_light_position = Vec4(previous->light_position_m, 0.0f);
            uniforms.prev_light_direction = Vec4(previous->light_direction, 0.0f);
            uniforms.curr_light_position = Vec4(current->light_position_m, 0.0f);
            uniforms.curr_light_direction = Vec4(current->light_direction, 0.0f);
        }
    }
    temporal_[slot].uniforms->write(&uniforms, sizeof(uniforms));
}

void CloudShadowFilterPass::record(rhi::CommandList& commands, u32 frame) {
    if (!valid() || !active()) {
        return;
    }
    const u32 slot = frame % kFramesInFlight;
    const u32 groups = (resolution_ + 7u) / 8u;

    if (temporal_active() && source_ != nullptr) {
 // These textures are pass-owned intermediates, not frame-graph imports, so this pass owns
 // their transitions. History is sampled from the previous frame; the output is written as
 // a storage image this frame.
        commands.transition(*temporal_[slot].history, rhi::TextureLayout::ShaderRead);
        commands.transition(*temporal_[slot].output, rhi::TextureLayout::General);
        commands.bind_compute_pipeline(*temporal_pipeline_);
        commands.bind_compute_descriptor_set(0, *temporal_[slot].set);
        commands.dispatch(groups, groups, 1);
 // The temporal output becomes next frame's history. Copying instead of ping-ponging
 // keeps every descriptor binding stable across frames, so no set is ever rebound while a
 // queued submission may still read it.
        commands.transition(*temporal_[slot].output, rhi::TextureLayout::TransferSrc);
        commands.transition(*temporal_[slot].history, rhi::TextureLayout::TransferDst);
        commands.copy_texture(*temporal_[slot].output, *temporal_[slot].history);
 // Next frame samples the new history; this frame's first spatial gather samples the
 // temporal output.
        commands.transition(*temporal_[slot].history, rhi::TextureLayout::ShaderRead);
        commands.transition(*temporal_[slot].output, rhi::TextureLayout::ShaderRead);
        temporal_[slot].has_content = true;
        commands.compute_to_graphics_barrier();
    }

    for (u32 iteration = 0; iteration < settings_.spatial_iterations; ++iteration) {
        const u32 edge = spatial_resolutions_[iteration];
        if (edge == 0) {
            continue;
        }
 // Iteration 0 uses the per-slot input set; later iterations use the shared chain sets.
        const bool is_input = iteration == 0;
        rhi::DescriptorSet* set = is_input ? spatial_input_sets_[slot].get()
                                           : spatial_sets_[iteration].get();
        if (set == nullptr) {
            continue;
        }
 // The previous target was written as a storage image; the next gather samples it. The
 // current target is written as a storage image. Neither is a graph import.
        if (!is_input) {
            commands.transition(*spatial_targets_[iteration - 1],
                                rhi::TextureLayout::ShaderRead);
        }
        commands.transition(*spatial_targets_[iteration], rhi::TextureLayout::General);
        commands.bind_compute_pipeline(*spatial_pipeline_);
        commands.bind_compute_descriptor_set(0, *set);
        commands.dispatch((edge + 7u) / 8u, (edge + 7u) / 8u, 1);
        commands.compute_to_graphics_barrier();
    }
}

} // namespace whale::renderer
