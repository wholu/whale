// GlintPassImpl.cpp - The GPU pass: create, configure, update_frame, records, graph.
//
// Split out of engine/renderer/src/Glint.cpp by the module-layout split lane. The
// definitions moved verbatim; the shared helpers now live in GlintSupport.h.

#include "whale/renderer/Glint.h"

#include "whale/core/Log.h"
#include "whale/renderer/LightDirection.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <string>


#include "GlintSupport.h"

namespace whale::renderer {

GlintPass::GlintPass() = default;
GlintPass::~GlintPass() = default;

bool GlintPass::create(rhi::Device& device, const std::filesystem::path& trace_shader,
                       const std::filesystem::path& update_shader,
                       const std::filesystem::path& border_shader,
                       const std::filesystem::path& bounds_shader) {
    destroy();
    device_ = &device;
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        WHALE_LOG_WARN("glint", "compute or storage images are unavailable; Glint stays disabled");
        device_ = nullptr;
        return false;
    }

    static const rhi::DescriptorBinding probe_state_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {4, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {5, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding ibl_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding update_output_bindings[] = {
        {0, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding bounds_input_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding bounds_atlas_bindings[] = {
        {0, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute},
    };
    probe_state_layout_ = device.create_descriptor_set_layout(probe_state_bindings);
    ibl_layout_ = device.create_descriptor_set_layout(ibl_bindings);
    update_output_layout_ = device.create_descriptor_set_layout(update_output_bindings);
    bounds_input_layout_ = device.create_descriptor_set_layout(bounds_input_bindings);
    bounds_atlas_layout_ = device.create_descriptor_set_layout(bounds_atlas_bindings);
    if (!probe_state_layout_ || !ibl_layout_ || !update_output_layout_ || !bounds_input_layout_ ||
        !bounds_atlas_layout_) {
        WHALE_LOG_ERROR("glint", "failed to create descriptor layouts");
        destroy();
        return false;
    }

    rhi::SamplerDesc point_desc;
    point_desc.linear = false;
    point_desc.repeat = false;
    point_desc.mip_linear = false;
    point_sampler_ = device.create_sampler(point_desc);

    rhi::SamplerDesc ibl_desc;
    ibl_desc.linear = true;
    ibl_desc.repeat = false;
    ibl_desc.mip_linear = true;
    ibl_sampler_ = device.create_sampler(ibl_desc);
    if (!point_sampler_ || !ibl_sampler_) {
        WHALE_LOG_ERROR("glint", "failed to create samplers");
        destroy();
        return false;
    }

    const auto make_pipeline = [&](const std::filesystem::path& path,
                                   std::span<const rhi::DescriptorSetLayout*> layouts,
                                   const char* name) -> std::unique_ptr<rhi::Pipeline> {
        const std::vector<u8> code = read_binary_file(path);
        if (code.empty()) {
            WHALE_LOG_ERROR("glint", "failed to read '{}'", path.string());
            return nullptr;
        }
        rhi::ComputePipelineDesc desc;
        desc.spirv = code;
        desc.descriptor_layouts = layouts;
        desc.name = name;
        return device.create_compute_pipeline(desc);
    };

    const rhi::DescriptorSetLayout* trace_layouts[] = {probe_state_layout_.get(), ibl_layout_.get()};
    trace_pipeline_ = make_pipeline(trace_shader, trace_layouts, "glint.probe_trace");
    const rhi::DescriptorSetLayout* update_layouts[] = {probe_state_layout_.get(),
                                                        update_output_layout_.get()};
    update_pipeline_ = make_pipeline(update_shader, update_layouts, "glint.probe_update");
    border_pipeline_ = make_pipeline(border_shader, update_layouts, "glint.probe_border");
    const rhi::DescriptorSetLayout* bounds_layouts[] = {bounds_input_layout_.get(),
                                                        bounds_atlas_layout_.get()};
    if (!bounds_shader.empty()) {
        bounds_pipeline_ = make_pipeline(bounds_shader, bounds_layouts, "glint.probe_bounds");
    }
    if (!trace_pipeline_ || !update_pipeline_ || !border_pipeline_) {
        destroy();
        return false;
    }
    return true;
}

void GlintPass::destroy() {
    bounds_slots_.clear();
    slots_.clear();
    probe_bounds_.reset();
    probe_state_.reset();
    rays_.reset();
    boxes_.reset();
    depth_atlas_.reset();
    irradiance_atlas_.reset();
    bounds_pipeline_.reset();
    border_pipeline_.reset();
    update_pipeline_.reset();
    trace_pipeline_.reset();
    ibl_sampler_.reset();
    point_sampler_.reset();
    bounds_atlas_layout_.reset();
    bounds_input_layout_.reset();
    update_output_layout_.reset();
    ibl_layout_.reset();
    probe_state_layout_.reset();
    device_ = nullptr;
    box_records_.clear();
    schedule_.clear();
    schedule_count_ = 0;
    probe_last_traced_.clear();
    world_selection_ = GlintWorldSelection{};
    enabled_ = false;
}

bool GlintPass::valid() const { return device_ != nullptr && update_pipeline_ != nullptr; }

bool GlintPass::create_atlases(u32 width, u32 height) {
    rhi::TextureDesc color_desc;
    color_desc.width = width;
    color_desc.height = height;
    color_desc.format = rhi::TextureFormat::Rgba16Float;
    color_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                       rhi::TextureUsage::TransferDst | rhi::TextureUsage::TransferSrc;
    color_desc.name = "glint_irradiance_atlas";
    irradiance_atlas_ = device_->create_texture(color_desc);
    rhi::TextureDesc depth_desc = color_desc;
    depth_desc.name = "glint_depth_atlas";
    depth_atlas_ = device_->create_texture(depth_desc);
    if (!irradiance_atlas_ || !depth_atlas_) {
        WHALE_LOG_ERROR("glint", "failed to create the probe atlases ({}x{})", width, height);
        return false;
    }
    // Clear both atlases once so texels that have not been traced yet read as invalid
    // (depth alpha 0) and interpolate through the IBL fallback.
    const bool cleared = device_->submit_immediate([&](rhi::CommandList& commands) {
        for (rhi::Texture* texture : {irradiance_atlas_.get(), depth_atlas_.get()}) {
            commands.transition(*texture, rhi::TextureLayout::TransferDst);
            commands.clear_color(*texture, rhi::ClearColor{0.0f, 0.0f, 0.0f, 0.0f});
            commands.transition(*texture, rhi::TextureLayout::General);
        }
    });
    if (!cleared) {
        WHALE_LOG_ERROR("glint", "failed to clear the probe atlases");
        return false;
    }
    return true;
}

bool GlintPass::create_slots() {
    // One slot per RHI frame in flight and deferred-lighting ring slot. The probe volume block is
    // per-frame (sun, frame counter, update range); the atlases and state persist.
    const usize slot_count = std::max<usize>(2, device_->frames_in_flight());
    slots_.clear();
    slots_.resize(slot_count);
    for (FrameSlot& slot : slots_) {
        slot.volume = device_->create_buffer(nullptr, sizeof(GlintGpuVolume),
                                             rhi::BufferUsage::Uniform);
        slot.schedule = device_->create_buffer(nullptr, sizeof(u32) * volume_.probe_count(),
                                               rhi::BufferUsage::StorageDynamic);
        slot.probe_state = device_->create_descriptor_set(*probe_state_layout_);
        slot.ibl = device_->create_descriptor_set(*ibl_layout_);
        slot.update_output = device_->create_descriptor_set(*update_output_layout_);
        if (!slot.volume || !slot.schedule || !slot.probe_state || !slot.ibl ||
            !slot.update_output) {
            WHALE_LOG_ERROR("glint", "failed to allocate per-frame resources");
            return false;
        }
        slot.probe_state->write_uniform_buffer(0, *slot.volume, sizeof(GlintGpuVolume));
        slot.probe_state->write_storage_buffer(1, *probe_state_, probe_state_->size());
        slot.probe_state->write_storage_buffer(2, *boxes_,
                                               sizeof(GlintGpuBox) *
                                                   std::max<usize>(box_records_.size(), 1));
        slot.probe_state->write_storage_buffer(3, *rays_, rays_->size());
        slot.probe_state->write_storage_buffer(4, *probe_bounds_, probe_bounds_->size());
        slot.probe_state->write_storage_buffer(5, *slot.schedule, slot.schedule->size());
        slot.update_output->write_storage_image(0, *irradiance_atlas_);
        slot.update_output->write_storage_image(1, *depth_atlas_);
    }
    bounds_slots_.clear();
    bounds_slots_.resize(slot_count);
    for (usize index = 0; index < slot_count; ++index) {
        BoundsSlot& bounds = bounds_slots_[index];
        bounds.input = device_->create_descriptor_set(*bounds_input_layout_);
        bounds.atlas = device_->create_descriptor_set(*bounds_atlas_layout_);
        if (!bounds.input || !bounds.atlas) {
            WHALE_LOG_ERROR("glint", "failed to allocate probe bounds descriptors");
            return false;
        }
        bounds.input->write_uniform_buffer(0, *slots_[index].volume, sizeof(GlintGpuVolume));
        bounds.input->write_storage_buffer(1, *probe_bounds_, probe_bounds_->size());
        bounds.input->write_storage_buffer(2, *probe_state_, probe_state_->size());
        bounds.input->write_storage_buffer(3, *slots_[index].schedule,
                                           slots_[index].schedule->size());
        bounds.atlas->write_combined_image_sampler(0, *irradiance_atlas_, *point_sampler_);
        bounds.atlas->write_combined_image_sampler(1, *depth_atlas_, *point_sampler_);
    }
    return true;
}

bool GlintPass::configure(const GlintVolume& volume, std::span<const GlintBox> boxes,
                          const GlintSun& sun) {
    if (!valid()) {
        return false;
    }
    GlintVolume clamped = volume;
    const f32 requested_intensity = clamped.intensity;
    clamped.intensity = glint_clamp_intensity(clamped.intensity);
    clamped.max_ray_radiance = glint_clamp_ray_radiance(clamped.max_ray_radiance);
    clamped.clamp_expand = glint_clamp_tightness(clamped.clamp_expand);
    clamped.world_radius = std::clamp(clamped.world_radius, 1.0f, 4096.0f);
    clamped.world_core = std::clamp(clamped.world_core, 0.05f, 0.95f);
    clamped.world_snap = std::clamp(clamped.world_snap, 0.05f, 1.0f);
    clamped.far_field_weight = std::clamp(clamped.far_field_weight, 0.0f, 1.0f);
    clamped.temporal_max_history = std::clamp(clamped.temporal_max_history, 0.0f, 1.0f);
    if (clamped.world) {
        clamped.update_budget = std::min(clamped.update_budget, kGlintWorldMaxBudget);
    }
    const u64 probe_count_64 = static_cast<u64>(clamped.dims[0]) * clamped.dims[1] * clamped.dims[2];
    if (probe_count_64 > 0u && probe_count_64 <= std::numeric_limits<u32>::max()) {
        clamped.update_budget =
            std::clamp(clamped.update_budget, 1u, static_cast<u32>(probe_count_64));
    }
    if (clamped.intensity != requested_intensity) {
        WHALE_LOG_WARN("glint", "glint intensity {} is outside [{}, {}]; using {}", requested_intensity,
                     kGlintMinIntensity, kGlintMaxIntensity, clamped.intensity);
    }
    if (!clamped.valid()) {
        WHALE_LOG_ERROR("glint", "invalid probe volume: dims {}x{}x{}, {} rays", clamped.dims[0],
                      clamped.dims[1], clamped.dims[2], clamped.rays);
        enabled_ = false;
        return false;
    }

    const bool volume_changed = clamped.dims != volume_.dims || !irradiance_atlas_ ||
                                !depth_atlas_;
    volume_ = clamped;
    sun_ = sun;
    configured_rays_ = volume_.rays;
    configured_probe_count_ = volume_.probe_count();
    configured_budget_ = std::min(volume_.update_budget, configured_probe_count_);
    configured_dims_ = volume_.dims;
    box_records_.assign(boxes.begin(), boxes.end());
    if (box_records_.empty()) {
        // A degenerate scene still needs one box so the storage descriptor is never empty.
        box_records_.push_back(
            GlintBox{{-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}, Vec3::zero(), 0.0f});
        enabled_ = false;
    } else {
        enabled_ = true;
    }

    if (volume_changed) {
        if (!create_atlases(volume.irradiance_width(), volume.irradiance_height())) {
            enabled_ = false;
            return false;
        }
    }

    const auto replace_buffer = [&](std::unique_ptr<rhi::Buffer>& buffer, const void* data,
                                    u64 size) {
        buffer = device_->create_buffer(data, size, rhi::BufferUsage::Storage);
        return buffer != nullptr;
    };
    std::vector<GlintGpuBox> gpu_boxes(box_records_.size());
    for (usize index = 0; index < box_records_.size(); ++index) {
        const GlintBox& source = box_records_[index];
        GlintGpuBox& target = gpu_boxes[index];
        target.min[0] = source.min.x;
        target.min[1] = source.min.y;
        target.min[2] = source.min.z;
        target.max_emissive[0] = source.max.x;
        target.max_emissive[1] = source.max.y;
        target.max_emissive[2] = source.max.z;
        target.max_emissive[3] = source.emissive;
        target.albedo[0] = source.albedo.x;
        target.albedo[1] = source.albedo.y;
        target.albedo[2] = source.albedo.z;
    }
    // Host-visible storage: update_boxes() rewrites the proxy list in place when the sample edits
    // a box (the --lava emissive pulse); every trace runs after that write, mirroring the
    // local-light block's once-per-frame upload.
    boxes_ = device_->create_buffer(gpu_boxes.data(), sizeof(GlintGpuBox) * gpu_boxes.size(),
                                    rhi::BufferUsage::StorageDynamic);
    if (boxes_ == nullptr) {
        WHALE_LOG_ERROR("glint", "failed to upload the box proxy buffer");
        enabled_ = false;
        return false;
    }
    const usize probe_count = volume_.probe_count();
    schedule_.assign(probe_count, 0u);
    schedule_count_ = 0u;
    probe_last_traced_.assign(probe_count, kGlintProbeNeverTraced);
    world_selection_ = GlintWorldSelection{};
    std::vector<GlintGpuProbeState> states = std::vector<GlintGpuProbeState>(probe_count);
    for (GlintGpuProbeState& state : states) {
        state.offset[3] = -1.0f; // never traced -> first update replaces the history
    }
    if (!replace_buffer(probe_state_, states.data(), sizeof(GlintGpuProbeState) * probe_count)) {
        WHALE_LOG_ERROR("glint", "failed to create the probe state buffer");
        enabled_ = false;
        return false;
    }
    std::vector<GlintGpuProbeBounds> bounds = std::vector<GlintGpuProbeBounds>(probe_count);
    for (GlintGpuProbeBounds& record : bounds) {
        record.stats[0] = static_cast<f32>(volume_.rays);
        record.stats[3] = 0.0f;
    }
    if (!replace_buffer(probe_bounds_, bounds.data(), sizeof(GlintGpuProbeBounds) * probe_count)) {
        WHALE_LOG_ERROR("glint", "failed to create the probe bounds buffer");
        enabled_ = false;
        return false;
    }
    const usize traced_per_frame = std::min<usize>(volume_.update_budget, probe_count);
    const usize ray_count = traced_per_frame * volume_.rays;
    std::vector<GlintGpuRay> rays = std::vector<GlintGpuRay>(ray_count);
    if (!replace_buffer(rays_, rays.data(), sizeof(GlintGpuRay) * ray_count)) {
        WHALE_LOG_ERROR("glint", "failed to create the ray radiance buffer");
        enabled_ = false;
        return false;
    }
    if (!create_slots()) {
        enabled_ = false;
        return false;
    }
    WHALE_LOG_INFO("glint",
                 "probe volume {}x{}x{} ({} probes), {} rays, {} probes/frame, atlas {}x{}, "
                 "intensity {}, max ray radiance {}",
                 volume_.dims[0], volume_.dims[1], volume_.dims[2], probe_count, volume_.rays,
                 traced_per_frame, volume_.irradiance_width(), volume_.irradiance_height(),
                 volume_.intensity, volume_.max_ray_radiance);
    return true;
}

bool GlintPass::update_boxes(std::span<const GlintBox> boxes) {
    // A count change would desynchronise the probe schedule and world selection from the box list;
    // configure() is the path for geometry changes.
    if (device_ == nullptr || boxes_ == nullptr || boxes.size() != box_records_.size()) {
        return false;
    }
    for (usize index = 0; index < boxes.size(); ++index) {
        box_records_[index] = boxes[index];
    }
    // Same packing as configure(); kept inline here rather than shared because the two support
    // headers this file and the surface cache use must not both be included (kPi would be
    // ambiguous).
    std::vector<GlintGpuBox> gpu_boxes(box_records_.size());
    for (usize index = 0; index < box_records_.size(); ++index) {
        const GlintBox& source = box_records_[index];
        GlintGpuBox& target = gpu_boxes[index];
        target.min[0] = source.min.x;
        target.min[1] = source.min.y;
        target.min[2] = source.min.z;
        target.max_emissive[0] = source.max.x;
        target.max_emissive[1] = source.max.y;
        target.max_emissive[2] = source.max.z;
        target.max_emissive[3] = source.emissive;
        target.albedo[0] = source.albedo.x;
        target.albedo[1] = source.albedo.y;
        target.albedo[2] = source.albedo.z;
    }
    return boxes_->write(gpu_boxes.data(), sizeof(GlintGpuBox) * gpu_boxes.size());
}

void GlintPass::update_frame(const GlintVolume& volume, const GlintSun& sun, u64 frame_index,
                             const Vec3& camera_position) {
    volume_ = volume;
    volume_.intensity = glint_clamp_intensity(volume.intensity);
    volume_.max_ray_radiance = glint_clamp_ray_radiance(volume.max_ray_radiance);
    volume_.clamp_expand = glint_clamp_tightness(volume.clamp_expand);
    volume_.world_radius = std::clamp(volume.world_radius, 1.0f, 4096.0f);
    volume_.world_core = std::clamp(volume.world_core, 0.05f, 0.95f);
    volume_.world_snap = std::clamp(volume.world_snap, 0.05f, 1.0f);
    volume_.far_field_weight = std::clamp(volume.far_field_weight, 0.0f, 1.0f);
    volume_.temporal_max_history = std::clamp(volume.temporal_max_history, 0.0f, 1.0f);
    sun_ = sun;
    frame_index_ = frame_index;
    if (slots_.empty()) {
        return;
    }
    if (volume_.rays != configured_rays_ || volume_.probe_count() != configured_probe_count_ ||
        volume_.dims != configured_dims_) {
        WHALE_LOG_ERROR("glint", "per-frame probe geometry differs from configure(); keeping the "
                               "configured rays/dims so buffers cannot be overrun");
        volume_.rays = configured_rays_;
        volume_.dims = configured_dims_;
    }
    volume_.update_budget = std::min(volume_.update_budget, configured_budget_);
    if (volume_.world) {
        world_selection_ = glint_world_select(volume_, volume_.world_radius, volume_.world_core,
                                              volume_.world_snap, camera_position,
                                              world_selection_);
        volume_ = glint_world_volume(volume_, world_selection_, volume_.world_radius);
    } else {
        world_selection_ = GlintWorldSelection{};
    }
    if (world_selection_.generation != world_generation_) {
        // A snap remaps every local probe onto a new world cell: the per-local staleness shadow
        // describes the previous grid, so the whole volume restarts as never-traced.
        world_generation_ = world_selection_.generation;
        std::fill(probe_last_traced_.begin(), probe_last_traced_.end(), kGlintProbeNeverTraced);
    }
    const u32 world_budget = std::min(
        volume_.update_budget,
        volume_.world ? std::min(kGlintWorldMaxBudget, volume_.probe_count()) : volume_.probe_count());
    if (volume_.world && !schedule_.empty()) {
        schedule_count_ = glint_world_schedule(volume_, world_selection_, camera_position,
                                               world_budget, frame_index, schedule_,
                                               probe_last_traced_);
        // Stamp the shadow: a scheduled probe's staleness restarts this frame. The schedule
        // itself is already capped at probe_count by the scheduler contract.
        for (u32 index = 0; index < schedule_count_ && index < probe_last_traced_.size(); ++index) {
            probe_last_traced_[schedule_[index]] = static_cast<u32>(frame_index);
        }
    } else {
        schedule_count_ = world_budget;
    }
    const usize slot = static_cast<usize>(frame_index % slots_.size());
    FrameSlot& bound = slots_[slot];
    if (bound.schedule && !schedule_.empty()) {
        const usize entries = std::max<usize>(schedule_count_, 1u);
        bound.schedule->write(schedule_.data(), sizeof(u32) * entries);
    }

    const GlintVolume& volume_clamped = volume_;
    GlintGpuVolume gpu{};
    gpu.origin[0] = volume_clamped.origin.x;
    gpu.origin[1] = volume_clamped.origin.y;
    gpu.origin[2] = volume_clamped.origin.z;
    const Vec3 step = volume_clamped.spacing();
    gpu.spacing[0] = step.x;
    gpu.spacing[1] = step.y;
    gpu.spacing[2] = step.z;
    gpu.dims[0] = volume_clamped.dims[0];
    gpu.dims[1] = volume_clamped.dims[1];
    gpu.dims[2] = volume_clamped.dims[2];
    gpu.dims[3] = volume_clamped.probe_count();
    gpu.params[0] = volume_clamped.intensity;
    gpu.params[1] = volume_clamped.hysteresis;
    gpu.params[2] = volume_clamped.max_distance;
    gpu.params[3] = volume_clamped.relocation_threshold;
    gpu.tracing[0] = volume_clamped.rays;
    gpu.tracing[1] = volume_clamped.seed;
    gpu.tracing[2] = static_cast<u32>(frame_index);
    gpu.tracing[3] = enabled_ ? 1u : 0u;
    gpu.atlas[0] = kGlintIrradianceTexels;
    gpu.atlas[1] = kGlintDepthTexels;
    gpu.atlas[2] = volume_clamped.atlas_tiles_x();
    gpu.atlas[3] = volume_clamped.atlas_tiles_y();
    const Vec3 sun_direction = safe_light_direction(sun.direction);
    gpu.sun_direction[0] = sun_direction.x;
    gpu.sun_direction[1] = sun_direction.y;
    gpu.sun_direction[2] = sun_direction.z;
    gpu.sun_color[0] = sun.color.x;
    gpu.sun_color[1] = sun.color.y;
    gpu.sun_color[2] = sun.color.z;
    gpu.sky_ambient[0] = sun.ambient.x;
    gpu.sky_ambient[1] = sun.ambient.y;
    gpu.sky_ambient[2] = sun.ambient.z;
    gpu.scene[0] = enabled_ ? static_cast<u32>(box_records_.size()) : 0u;
    const u32 budget = volume_.world
                           ? schedule_count_
                           : std::max(1u, std::min(volume.update_budget, volume.probe_count()));
    gpu.scene[1] = static_cast<u32>((frame_index * budget) % volume.probe_count());
    gpu.scene[2] = budget;
    gpu.scene[3] = uniform_sky_ ? 1u : 0u;
    gpu.camera_position[0] = camera_position.x;
    gpu.camera_position[1] = camera_position.y;
    gpu.camera_position[2] = camera_position.z;
    gpu.limits[0] = volume_clamped.max_ray_radiance;
    gpu.limits[1] = kGlintEdgeFade;
    gpu.limits[2] = kGlintFullSupport;
    // --glint-clamp tightness travels in the reserved limits.w so the std140 block stays 208 B.
    gpu.limits[3] = volume_clamped.clamp_expand;
    gpu.quality[0] = volume_clamped.quality & kGlintQualityMask;
    gpu.quality[1] = static_cast<u32>(frame_index & 0xFFFFu);
    gpu.quality[2] = (volume_clamped.quality & kGlintQualityDebug) != 0u ? 15u : 0u;
    gpu.world[0] = volume_clamped.world ? 1.0f : 0.0f;
    gpu.world[1] = volume_clamped.far_field_weight;
    gpu.world[2] = volume_clamped.temporal_max_history;
    gpu.world[3] = kGlintFarSunVisibility;
    gpu.residency[0] = world_selection_.rotation[0];
    gpu.residency[1] = world_selection_.rotation[1];
    gpu.residency[2] = world_selection_.rotation[2];
    gpu.residency[3] = world_selection_.generation;
    constexpr i64 kAnchorBias = 1 << 20;
    gpu.anchors[0] = static_cast<u32>(world_selection_.anchor[0] + kAnchorBias);
    gpu.anchors[1] = static_cast<u32>(world_selection_.anchor[1] + kAnchorBias);
    gpu.anchors[2] = static_cast<u32>(world_selection_.anchor[2] + kAnchorBias);
    gpu.anchors[3] = 0u;
    bound.volume->write(&gpu, sizeof(gpu));
}

const rhi::Buffer* GlintPass::volume_buffer() const {
    if (slots_.empty()) {
        return nullptr;
    }
    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    return slots_[slot].volume.get();
}

const rhi::Buffer* GlintPass::volume_buffer_for(u64 frame_index) const {
    if (slots_.empty()) {
        return nullptr;
    }
    const usize slot = static_cast<usize>(frame_index % slots_.size());
    return slots_[slot].volume.get();
}

void GlintPass::record_bounds(rhi::CommandList& commands) {
    if (slots_.empty() || !enabled_ || !bounds_pipeline_ || bounds_slots_.empty()) {
        return;
    }
    if ((volume_.quality & (kGlintQualityClamp | kGlintQualityAdaptive)) == 0u) {
        return;
    }
    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    BoundsSlot& bound = bounds_slots_[slot];
    commands.bind_compute_pipeline(*bounds_pipeline_);
    commands.bind_compute_descriptor_set(0, *bound.input);
    commands.bind_compute_descriptor_set(1, *bound.atlas);
    const u32 budget = volume_.world
                           ? std::max(1u, schedule_count_)
                           : std::max(1u, std::min(volume_.update_budget, volume_.probe_count()));
    commands.dispatch(budget);
}

void GlintPass::record_trace(rhi::CommandList& commands) {
    if (slots_.empty() || !enabled_) {
        return;
    }
    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    FrameSlot& bound = slots_[slot];
    commands.bind_compute_pipeline(*trace_pipeline_);
    commands.bind_compute_descriptor_set(kProbeStateSet, *bound.probe_state);
    commands.bind_compute_descriptor_set(kIblSet, *bound.ibl);
    const u32 budget = volume_.world
                           ? std::max(1u, schedule_count_)
                           : std::max(1u, std::min(volume_.update_budget, volume_.probe_count()));
    commands.dispatch(budget);
}

void GlintPass::record_update(rhi::CommandList& commands) {
    if (slots_.empty() || !enabled_) {
        return;
    }
    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    FrameSlot& bound = slots_[slot];
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
    commands.bind_compute_pipeline(*update_pipeline_);
    commands.bind_compute_descriptor_set(kIrradianceUpdateSet, *bound.probe_state);
    commands.bind_compute_descriptor_set(kUpdateOutputSet, *bound.update_output);
    const u32 budget = volume_.world
                           ? std::max(1u, schedule_count_)
                           : std::max(1u, std::min(volume_.update_budget, volume_.probe_count()));
    commands.dispatch((kGlintIrradianceTexels + kUpdateGroup - 1) / kUpdateGroup,
                      (kGlintIrradianceTexels + kUpdateGroup - 1) / kUpdateGroup,
                      budget);
}

void GlintPass::record_border(rhi::CommandList& commands) {
    if (slots_.empty() || !enabled_) {
        return;
    }
    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    FrameSlot& bound = slots_[slot];
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
    commands.bind_compute_pipeline(*border_pipeline_);
    commands.bind_compute_descriptor_set(kIrradianceUpdateSet, *bound.probe_state);
    commands.bind_compute_descriptor_set(kUpdateOutputSet, *bound.update_output);
    const u32 budget = volume_.world
                           ? std::max(1u, schedule_count_)
                           : std::max(1u, std::min(volume_.update_budget, volume_.probe_count()));
    commands.dispatch((kGlintIrradianceTexels + kUpdateGroup - 1) / kUpdateGroup,
                      (kGlintIrradianceTexels + kUpdateGroup - 1) / kUpdateGroup,
                      budget);
}

void GlintPass::set_ibl_texture(const rhi::Texture& irradiance_cube) {
    for (FrameSlot& slot : slots_) {
        if (slot.ibl) {
            slot.ibl->write_combined_image_sampler(0, irradiance_cube, *ibl_sampler_);
        }
    }
}

void GlintPass::record_probe_passes(rhi::CommandList& commands) {
    if (!valid() || !enabled_ || slots_.empty()) {
        return;
    }
    commands.transition(*irradiance_atlas_, rhi::TextureLayout::ShaderRead);
    commands.transition(*depth_atlas_, rhi::TextureLayout::ShaderRead);
    record_bounds(commands);
    commands.transition(*irradiance_atlas_, rhi::TextureLayout::General);
    commands.transition(*depth_atlas_, rhi::TextureLayout::General);
    record_trace(commands);
    record_update(commands);
    record_border(commands);
}

bool GlintPass::add_to_graph(FrameGraph& graph, TextureHandle irradiance_cube,
                             TextureHandle& out_irradiance, TextureHandle& out_depth) {
    out_irradiance = FrameGraph::kInvalid;
    out_depth = FrameGraph::kInvalid;
    if (!valid() || !enabled_ || irradiance_cube == FrameGraph::kInvalid) {
        return false;
    }
    rhi::Texture* cube = graph.texture(irradiance_cube);
    if (cube == nullptr) {
        return false;
    }
    set_ibl_texture(*cube);
    out_irradiance = graph.import_texture(*irradiance_atlas_);
    out_depth = graph.import_texture(*depth_atlas_);
    if (out_irradiance == FrameGraph::kInvalid || out_depth == FrameGraph::kInvalid) {
        return false;
    }

    // The bounds pass reads a snapshot of the previous frame's atlas and writes the small
    // per-probe bounds buffer; the trace/update passes then read that buffer instead of racing
    // on tiles written by other groups. An explicit dependency orders bounds -> trace -> update.
    const std::array<TextureHandle, 2> atlas_reads = {out_irradiance, out_depth};
    const std::array<TextureHandle, 2> writes = {out_irradiance, out_depth};
    if ((volume_.quality & (kGlintQualityClamp | kGlintQualityAdaptive)) != 0u &&
        bounds_pipeline_) {
        graph.add_compute_pass("glint.probe_bounds", atlas_reads,
                               std::span<const TextureHandle>(),
                               [this](rhi::CommandList& commands) { record_bounds(commands); });
    }
    graph.add_compute_pass("glint.probe_trace", std::span<const TextureHandle>(),
                           std::span<const TextureHandle>(), [this](rhi::CommandList& commands) {
                               record_trace(commands);
                           });
    if ((volume_.quality & (kGlintQualityClamp | kGlintQualityAdaptive)) != 0u &&
        bounds_pipeline_) {
        graph.add_pass_dependency("glint.probe_trace", "glint.probe_bounds");
    }
    graph.add_compute_pass(
        "glint.probe_update", std::span<const TextureHandle>(), writes,
        [this](rhi::CommandList& commands) { record_update(commands); });
    graph.add_compute_pass(
        "glint.probe_border", std::span<const TextureHandle>(), writes,
        [this](rhi::CommandList& commands) { record_border(commands); });
    graph.add_pass_dependency("glint.probe_update", "glint.probe_trace");
    graph.add_pass_dependency("glint.probe_border", "glint.probe_update");
    graph.add_read("glint.probe_trace", irradiance_cube);
    return true;
}


} // namespace whale::renderer
