#include "whale/renderer/GlintReflections.h"

#include "whale/core/Log.h"
#include "whale/renderer/GlintSurfaces.h"

#include <array>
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

constexpr u32 kReflectionBindings = 19;

std::array<rhi::DescriptorBinding, kReflectionBindings> common_bindings(bool storage_output) {
    std::array<rhi::DescriptorBinding, kReflectionBindings> bindings{};
    bindings[0] = {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute};
    for (u32 index = 1; index <= 6; ++index) {
        bindings[index] = {index, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute};
    }
    bindings[7] = {7, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute};
    bindings[8] = {8, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute};
    bindings[9] = {9, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute};
    bindings[10] = {10, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute};
    bindings[11] = {11, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute};
    bindings[12] = {12, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute};
    bindings[13] = {13, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute};
    bindings[14] = {14, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Compute};
    bindings[15] = {15, storage_output ? rhi::DescriptorType::StorageImage
                                       : rhi::DescriptorType::CombinedImageSampler,
                    rhi::ShaderStage::Compute};
    // HZB max-depth pyramid, written by glint.hzb_build and read by the trace pass.
    bindings[16] = {16, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute};
    // Second-generation indirect atlas (glint-bounce2). Declared by the composite's shader only, but
    // present in every reflection layout so one descriptor writer serves all three sets.
    bindings[17] = {17, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute};
    // Packed local lights (GIP-5). glint_surface.glsl declares this block unconditionally, so every
    // pipeline that includes the surface helpers needs the binding whether or not it reads it.
    bindings[18] = {18, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute};
    return bindings;
}

} // namespace

GlintReflectionsPass::GlintReflectionsPass() = default;
GlintReflectionsPass::~GlintReflectionsPass() = default;

bool GlintReflectionsPass::create(rhi::Device& device, const std::filesystem::path& trace_shader,
                                  const std::filesystem::path& denoise_shader,
                                  const std::filesystem::path& composite_shader,
                                  const std::filesystem::path& hzb_build_shader) {
    destroy();
    device_ = &device;
    if (!device.capabilities().compute || !device.capabilities().storage_image) {
        WHALE_LOG_WARN("glint", "compute or storage images unavailable; Glint reflections disabled");
        device_ = nullptr;
        return false;
    }

    const std::array<rhi::DescriptorBinding, kReflectionBindings> trace_bindings = common_bindings(true);
    trace_layout_ = device.create_descriptor_set_layout(trace_bindings);
    // The composite is the only reflection shader that reads the surface radiance, so it is the one
    // place the second-bounce total can be added. Only the output bindings differ from trace/denoise.
    std::array<rhi::DescriptorBinding, kReflectionBindings> composite_bindings = trace_bindings;
    composite_bindings[15] = {15, rhi::DescriptorType::CombinedImageSampler,
                              rhi::ShaderStage::Compute};
    composite_bindings[16] = {16, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute};
    composite_layout_ = device.create_descriptor_set_layout(composite_bindings);
    const std::array<rhi::DescriptorBinding, 2> hzb_bindings = {
        rhi::DescriptorBinding{0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        rhi::DescriptorBinding{1, rhi::DescriptorType::CombinedImageSampler,
                               rhi::ShaderStage::Compute},
    };
    hzb_layout_ = device.create_descriptor_set_layout(hzb_bindings);
    if (!trace_layout_ || !composite_layout_ || !hzb_layout_) {
        WHALE_LOG_ERROR("glint", "failed to create the reflection descriptor layouts");
        destroy();
        return false;
    }

    rhi::SamplerDesc point_desc;
    point_desc.linear = false;
    point_desc.repeat = false;
    point_desc.mip_linear = false;
    point_sampler_ = device.create_sampler(point_desc);
    rhi::SamplerDesc linear_desc;
    linear_desc.linear = true;
    linear_desc.repeat = false;
    linear_desc.mip_linear = true;
    linear_sampler_ = device.create_sampler(linear_desc);
    if (!point_sampler_ || !linear_sampler_) {
        destroy();
        return false;
    }

    const auto make_pipeline = [&](const std::filesystem::path& path,
                                   const rhi::DescriptorSetLayout* layout, const char* name) {
        const std::vector<u8> code = read_shader(path);
        if (code.empty()) {
            WHALE_LOG_ERROR("glint", "failed to read '{}'", path.string());
            return std::unique_ptr<rhi::Pipeline>{};
        }
        rhi::ComputePipelineDesc desc;
        desc.spirv = code;
        const rhi::DescriptorSetLayout* layouts[] = {layout};
        desc.descriptor_layouts = layouts;
        desc.name = name;
        return device.create_compute_pipeline(desc);
    };
    trace_pipeline_ = make_pipeline(trace_shader, trace_layout_.get(), "glint.reflection.trace");
    denoise_pipeline_ = make_pipeline(denoise_shader, trace_layout_.get(), "glint.reflection.denoise");
    composite_pipeline_ =
        make_pipeline(composite_shader, composite_layout_.get(), "glint.reflection.composite");
    if (!hzb_build_shader.empty()) {
        const std::vector<u8> code = read_shader(hzb_build_shader);
        if (code.empty()) {
            WHALE_LOG_ERROR("glint", "failed to read '{}'", hzb_build_shader.string());
        } else {
            rhi::ComputePipelineDesc desc;
            desc.spirv = code;
            const rhi::DescriptorSetLayout* layouts[] = {hzb_layout_.get()};
            desc.descriptor_layouts = layouts;
            desc.push_constant_size = 32;
            desc.name = "glint.hzb_build";
            hzb_pipeline_ = device.create_compute_pipeline(desc);
        }
    }
    if (!trace_pipeline_ || !denoise_pipeline_ || !composite_pipeline_) {
        destroy();
        return false;
    }

    rhi::TextureDesc empty_desc;
    empty_desc.width = 1;
    empty_desc.height = 1;
    empty_desc.format = rhi::TextureFormat::Rgba16Float;
    empty_desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst;
    empty_desc.name = "glint_reflection_empty";
    empty_texture_ = device.create_texture(empty_desc);
    const std::array<f32, 4> zero{0.0f, 0.0f, 0.0f, 0.0f};
    if (!empty_texture_ || !device.upload_texture(*empty_texture_, zero.data(), sizeof(zero))) {
        destroy();
        return false;
    }
    std::array<u8, sizeof(GlintGpuVolume)> volume{};
    empty_volume_ = device.create_buffer(volume.data(), volume.size(), rhi::BufferUsage::Uniform);
    if (!empty_volume_) {
        destroy();
        return false;
    }
    enabled_ = true;
    return true;
}

void GlintReflectionsPass::destroy() {
    slots_.clear();
    hzb_.reset();
    hzb_pipeline_.reset();
    hzb_layout_.reset();
    reflection_history_.reset();
    scene_history_.reset();
    empty_volume_.reset();
    empty_texture_.reset();
    output_.reset();
    denoised_.reset();
    trace_.reset();
    linear_sampler_.reset();
    point_sampler_.reset();
    composite_pipeline_.reset();
    denoise_pipeline_.reset();
    trace_pipeline_.reset();
    composite_layout_.reset();
    trace_layout_.reset();
    device_ = nullptr;
    enabled_ = false;
}

bool GlintReflectionsPass::valid() const {
    return device_ != nullptr && trace_pipeline_ != nullptr && composite_pipeline_ != nullptr;
}

bool GlintReflectionsPass::create_textures(u32 width, u32 height) {
    if (width_ == width && height_ == height && trace_ != nullptr) {
        return true;
    }
    width_ = width;
    height_ = height;

    const auto make_full = [&](const char* name, bool history) {
        rhi::TextureDesc desc;
        desc.width = width;
        desc.height = height;
        desc.format = rhi::TextureFormat::Rgba16Float;
        desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                     rhi::TextureUsage::TransferSrc | rhi::TextureUsage::TransferDst;
        desc.name = name;
        (void)history;
        return device_->create_texture(desc);
    };
    const auto make_half = [&](const char* name) {
        rhi::TextureDesc desc;
        desc.width = std::max(width / 2, 1u);
        desc.height = std::max(height / 2, 1u);
        desc.format = rhi::TextureFormat::Rgba16Float;
        desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                     rhi::TextureUsage::TransferSrc | rhi::TextureUsage::TransferDst;
        desc.name = name;
        return device_->create_texture(desc);
    };
    trace_ = make_half("glint_reflection_trace");
    denoised_ = make_half("glint_reflection_denoised");
    reflection_history_ = make_half("glint_reflection_history");
    output_ = make_full("glint_reflection_output", false);
    scene_history_ = make_full("glint_scene_history", true);
    if (!trace_ || !denoised_ || !reflection_history_ || !output_ || !scene_history_) {
        WHALE_LOG_ERROR("glint", "failed to allocate the reflection targets ({}x{})", width, height);
        return false;
    }
    // Max-depth pyramid, one R32F level per halving down to 1 x 1. The buffer is external to the
    // FrameGraph, like the surface-cache atlases; the build pass and the trace pass are ordered
    // by an explicit dependency.
    u64 hzb_size = 0;
    u32 hzb_width = width;
    u32 hzb_height = height;
    hzb_levels_ = 0;
    while (true) {
        hzb_size += static_cast<u64>(hzb_width) * hzb_height;
        ++hzb_levels_;
        if (hzb_width == 1u && hzb_height == 1u) {
            break;
        }
        hzb_width = std::max(hzb_width / 2u, 1u);
        hzb_height = std::max(hzb_height / 2u, 1u);
    }
    std::vector<u8> zeros(static_cast<usize>(hzb_size) * sizeof(f32), 0u);
    hzb_ = device_->create_buffer(zeros.data(), zeros.size(), rhi::BufferUsage::Storage);
    if (!hzb_) {
        WHALE_LOG_ERROR("glint", "failed to allocate the HZB pyramid");
        return false;
    }
    // History is cleared by graph clear passes on the first frame after (re)allocation. Creating
    // it here with submit_immediate would be illegal: add_to_graph runs while a frame is recording.
    clear_history_ = true;
    slots_.clear();
    return true;
}

bool GlintReflectionsPass::create_slots() {
    if (!slots_.empty()) {
        return true;
    }
    slots_.resize(std::max<usize>(2, device_->frames_in_flight()));
    for (FrameSlot& slot : slots_) {
        slot.params = device_->create_buffer(nullptr, sizeof(GlintGpuSurfaceParams),
                                             rhi::BufferUsage::Uniform);
        if (!slot.params) {
            WHALE_LOG_ERROR("glint", "failed to allocate reflection params");
            return false;
        }
    }
    return true;
}

void GlintReflectionsPass::write_params(const GlintSurfaceConfig& config, u32 width, u32 height,
                                        const Vec3& camera_position, const Mat4& view,
                                        const Mat4& projection, u32 card_count, u32 box_count,
                                        bool bounce2_available) {
    const u64 frame = device_->frame_index();
    const Mat4 current_view_projection = projection * view;
    if (frame == 0) {
        previous_view_projection_ = current_view_projection;
    } else {
        previous_view_projection_ = projection_ * view_;
    }
    view_ = view;
    projection_ = projection;
    frame_index_ = frame;

    GlintGpuSurfaceParams params{};
    params.camera_position[0] = camera_position.x;
    params.camera_position[1] = camera_position.y;
    params.camera_position[2] = camera_position.z;
    params.camera_position[3] = static_cast<f32>(frame & 0xFFFFFu);
    std::memcpy(params.view, view.m, sizeof(params.view));
    std::memcpy(params.projection, projection.m, sizeof(params.projection));
    const Mat4 inverse_projection = projection.inverse();
    std::memcpy(params.inverse_projection, inverse_projection.m, sizeof(params.inverse_projection));
    const Mat4 inverse_view_projection = current_view_projection.inverse();
    std::memcpy(params.inverse_view_projection, inverse_view_projection.m,
                sizeof(params.inverse_view_projection));
    std::memcpy(params.previous_view_projection, previous_view_projection_.m,
                sizeof(params.previous_view_projection));
    params.sun_direction[0] = 0.0f;
    params.sun_direction[3] = config.max_ray_radiance;
    params.ambient[3] = 80.0f;
    params.atlas[0] = config.atlas_pages;
    params.atlas[1] = kGlintSurfacePageSize;
    params.atlas[2] = kGlintSurfaceParentSlotSize;
    params.atlas[3] = kGlintSurfaceParentSlots;
    params.counts[0] = card_count;
    // counts.y = HZB level count (0 disables the traversal and keeps the linear 24-step path).
    // Gate on the actual pipeline: a missing/invalid hzb_build shader must fall back to linear,
    // not sample an uninitialised pyramid.
    const bool hzb_ready = config.hzb && hzb_pipeline_;
    params.counts[1] = hzb_ready ? hzb_levels_ : 0u;
    params.counts[2] = static_cast<u32>(config.debug);
    params.counts[3] = config.quality | (config.denoise ? kGlintQualityDenoise : 0u) |
                       (hzb_ready ? kGlintQualityHzb : 0u);
    params.tracing[0] = config.probe_spacing;
    params.tracing[1] = kGlintSurfacePageSize / config.probe_spacing;
    params.tracing[2] = kGlintSurfaceIndirectSize;
    params.misc[0] = config.radiosity_alpha;
    params.misc[1] = config.reflection_intensity;
    params.misc[2] = config.reflection_max_roughness;
    params.misc[3] = static_cast<f32>(box_count);
    params.viewport[0] = width;
    params.viewport[1] = height;
    params.viewport[2] = std::max(width / 2, 1u);
    params.viewport[3] = std::max(height / 2, 1u);
    // Second-bounce controls. The composite is the only reflection shader that reads the surface
    // radiance, so this is where the lane's gain and ceiling have to reach the GPU. Leaving them
    // zero made glint_sample_indirect_total() return the first generation for every pixel, which is
    // why --glint-bounce2 changed nothing. A lane that is off (or whose pipeline is missing) still
    // reports gain 0, so the image stays byte-identical.
    const bool bounce2_ready = config.bounce2 && bounce2_available;
    params.secondary[0] = bounce2_ready ? glint_clamp_bounce2_gain(config.bounce2_gain) : 0.0f;
    params.secondary[1] = config.max_ray_radiance;

    const usize slot = static_cast<usize>(frame % slots_.size());
    slots_[slot].params->write(&params, sizeof(params));
}

void GlintReflectionsPass::record_trace(rhi::CommandList& commands) {
    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    commands.bind_compute_pipeline(*trace_pipeline_);
    commands.bind_compute_descriptor_set(0, *slots_[slot].trace);
    commands.dispatch((width_ / 2 + 7) / 8, (height_ / 2 + 7) / 8, 1);
}

void GlintReflectionsPass::record_hzb_build(rhi::CommandList& commands) {
    if (!hzb_pipeline_ || slots_.empty() || hzb_levels_ == 0u) {
        return;
    }
    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    if (!slots_[slot].hzb) {
        return;
    }
    commands.bind_compute_pipeline(*hzb_pipeline_);
    commands.bind_compute_descriptor_set(0, *slots_[slot].hzb);
    u32 width = width_;
    u32 height = height_;
    u32 offset = 0;
    u32 previous_offset = 0;
    u32 previous_width = width;
    u32 previous_height = height;
    for (u32 level = 0; level < hzb_levels_; ++level) {
        const std::array<u32, 8> push = {level, width, height, offset,
                                         previous_offset, previous_width, previous_height, 1u};
        commands.push_compute_constants(push.data(), static_cast<u32>(sizeof(push)));
        commands.dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
        commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
        previous_offset = offset;
        previous_width = width;
        previous_height = height;
        offset += width * height;
        if (width == 1u && height == 1u) {
            break;
        }
        width = std::max(width / 2u, 1u);
        height = std::max(height / 2u, 1u);
    }
    // The HZB buffer is external to the FrameGraph; publish it before the trace dispatch.
    commands.memory_barrier(rhi::MemoryScope::Compute, rhi::MemoryScope::Compute);
}

void GlintReflectionsPass::record_denoise(rhi::CommandList& commands) {
    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    commands.bind_compute_pipeline(*denoise_pipeline_);
    commands.bind_compute_descriptor_set(0, *slots_[slot].denoise);
    commands.dispatch((width_ / 2 + 7) / 8, (height_ / 2 + 7) / 8, 1);
}

void GlintReflectionsPass::record_composite(rhi::CommandList& commands) {
    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    commands.bind_compute_pipeline(*composite_pipeline_);
    commands.bind_compute_descriptor_set(0, *slots_[slot].composite);
    commands.dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);
}

u64 GlintReflectionsPass::memory_bytes() const {
    const u64 full = static_cast<u64>(width_) * height_ * 8u;
    const u64 half = static_cast<u64>(std::max(width_ / 2, 1u)) *
                     std::max(height_ / 2, 1u) * 8u;
    u64 hzb = 0;
    u32 w = width_;
    u32 h = height_;
    while (w > 0u && h > 0u) {
        hzb += static_cast<u64>(w) * h * 4u;
        if (w == 1u && h == 1u) {
            break;
        }
        w = std::max(w / 2u, 1u);
        h = std::max(h / 2u, 1u);
    }
    return full * 2u + half * 3u + hzb;
}

TextureHandle GlintReflectionsPass::add_to_graph(
    FrameGraph& graph, const GlintReflectionInputs& inputs, const GlintSurfaceCachePass& cache,
    const GlintSurfaceConfig& config, u32 width, u32 height, const Vec3& camera_position,
    const Mat4& view, const Mat4& projection, const rhi::Buffer* probe_volume_block) {
    if (!enabled_ || !valid() || !cache.enabled() || cache.cards().empty() ||
        inputs.lit == FrameGraph::kInvalid || inputs.depth == FrameGraph::kInvalid ||
        inputs.normals == FrameGraph::kInvalid || inputs.material == FrameGraph::kInvalid) {
        WHALE_LOG_WARN("glint", "reflection chain skipped: invalid inputs or disabled cache");
        return FrameGraph::kInvalid;
    }
    if (!create_textures(width, height) || !create_slots()) {
        WHALE_LOG_WARN("glint", "reflection chain skipped: target allocation failed");
        return FrameGraph::kInvalid;
    }
    write_params(config, width, height, camera_position, view, projection,
                 static_cast<u32>(cache.cards().size()), cache.box_count(),
                 cache.bounce2_buffer() != nullptr);
    probe_volume_ = probe_volume_block != nullptr ? probe_volume_block : empty_volume_.get();

    const bool reflections = config.reflections;
    const bool debug = config.debug != GlintSurfaceDebugView::Off;
    if (!reflections && !debug) {
        return FrameGraph::kInvalid;
    }

    rhi::Texture* depth = graph.texture(inputs.depth);
    rhi::Texture* normals = graph.texture(inputs.normals);
    rhi::Texture* material = graph.texture(inputs.material);
    rhi::Texture* lit = graph.texture(inputs.lit);
    if (depth == nullptr || normals == nullptr || material == nullptr || lit == nullptr) {
        return FrameGraph::kInvalid;
    }
    const TextureHandle trace_handle = graph.import_texture(*trace_);
    const TextureHandle denoised_handle = graph.import_texture(*denoised_);
    const TextureHandle output_handle = graph.import_texture(*output_);
    const TextureHandle scene_history_handle = graph.import_texture(*scene_history_);
    const TextureHandle reflection_history_handle = graph.import_texture(*reflection_history_);
    if (trace_handle == FrameGraph::kInvalid || denoised_handle == FrameGraph::kInvalid ||
        output_handle == FrameGraph::kInvalid || scene_history_handle == FrameGraph::kInvalid ||
        reflection_history_handle == FrameGraph::kInvalid) {
        return FrameGraph::kInvalid;
    }
    const bool clear_history = clear_history_;
    if (clear_history) {
        graph.add_clear_pass("glint.reflection.clear_scene_history", scene_history_handle,
                             rhi::ClearColor{0.0f, 0.0f, 0.0f, 1.0f});
        graph.add_clear_pass("glint.reflection.clear_reflection_history", reflection_history_handle,
                             rhi::ClearColor{0.0f, 0.0f, 0.0f, 1.0f});
        clear_history_ = false;
    }

    const usize slot = static_cast<usize>(frame_index_ % slots_.size());
    FrameSlot& bound = slots_[slot];
    const rhi::Texture* probe_irradiance =
        cache.probe_irradiance() != nullptr ? cache.probe_irradiance() : empty_texture_.get();
    const rhi::Texture* probe_depth =
        cache.probe_depth() != nullptr ? cache.probe_depth() : empty_texture_.get();
    const rhi::Buffer* probe_state = cache.probe_state_buffer();
    if (probe_state == nullptr) {
        return FrameGraph::kInvalid;
    }

    bound.trace = device_->create_descriptor_set(*trace_layout_);
    bound.denoise = device_->create_descriptor_set(*trace_layout_);
    bound.composite = device_->create_descriptor_set(*composite_layout_);
    bound.hzb = device_->create_descriptor_set(*hzb_layout_);
    if (!bound.trace || !bound.denoise || !bound.composite || !bound.hzb) {
        return FrameGraph::kInvalid;
    }
    bound.hzb->write_storage_buffer(0, *hzb_, hzb_->size());
    bound.hzb->write_combined_image_sampler(1, *depth, *point_sampler_);
    const auto write_common = [&](rhi::DescriptorSet& set) {
        set.write_uniform_buffer(0, *bound.params, sizeof(GlintGpuSurfaceParams));
        set.write_storage_buffer(1, *cache.cards_buffer(), cache.cards_buffer()->size());
        set.write_storage_buffer(2, *cache.pages_buffer(), cache.pages_buffer()->size());
        set.write_storage_buffer(3, *cache.boxes_buffer(), cache.boxes_buffer()->size());
        set.write_storage_buffer(4, *cache.surface_buffer(), cache.surface_buffer()->size());
        set.write_storage_buffer(5, *cache.indirect_buffer(), cache.indirect_buffer()->size());
        set.write_storage_buffer(6, *cache.probe_buffer(), cache.probe_buffer()->size());
        set.write_combined_image_sampler(7, *probe_irradiance, *point_sampler_);
        set.write_combined_image_sampler(8, *probe_depth, *point_sampler_);
        set.write_storage_buffer(9, *probe_state, probe_state->size());
        set.write_uniform_buffer(10, *probe_volume_, sizeof(GlintGpuVolume));
    };
    write_common(*bound.trace);
    write_common(*bound.denoise);
    write_common(*bound.composite);
    bound.trace->write_combined_image_sampler(11, *depth, *point_sampler_);
    bound.trace->write_combined_image_sampler(12, *normals, *point_sampler_);
    bound.trace->write_combined_image_sampler(13, *material, *point_sampler_);
    bound.trace->write_combined_image_sampler(14, *scene_history_, *linear_sampler_);
    bound.trace->write_storage_image(15, *trace_);
    bound.trace->write_storage_buffer(16, *hzb_, hzb_->size());
    if (cache.bounce2_buffer() != nullptr) {
        bound.trace->write_storage_buffer(17, *cache.bounce2_buffer(),
                                          cache.bounce2_buffer()->size());
    }
    if (cache.local_lights_buffer() != nullptr) {
        bound.trace->write_uniform_buffer(18, *cache.local_lights_buffer(),
                                          sizeof(GlintLocalLightsGpu));
    }

    bound.denoise->write_combined_image_sampler(11, *trace_, *point_sampler_);
    bound.denoise->write_combined_image_sampler(12, *reflection_history_, *linear_sampler_);
    bound.denoise->write_combined_image_sampler(13, *depth, *point_sampler_);
    bound.denoise->write_combined_image_sampler(14, *normals, *point_sampler_);
    bound.denoise->write_storage_image(15, *denoised_);
    bound.denoise->write_storage_buffer(16, *hzb_, hzb_->size());
    if (cache.bounce2_buffer() != nullptr) {
        bound.denoise->write_storage_buffer(17, *cache.bounce2_buffer(),
                                            cache.bounce2_buffer()->size());
    }
    if (cache.local_lights_buffer() != nullptr) {
        bound.denoise->write_uniform_buffer(18, *cache.local_lights_buffer(),
                                            sizeof(GlintLocalLightsGpu));
    }

    bound.composite->write_combined_image_sampler(11, *lit, *linear_sampler_);
    bound.composite->write_combined_image_sampler(
        12, reflections ? *denoised_ : *empty_texture_, *linear_sampler_);
    bound.composite->write_combined_image_sampler(13, *depth, *point_sampler_);
    bound.composite->write_combined_image_sampler(14, *material, *point_sampler_);
    bound.composite->write_combined_image_sampler(15, *normals, *point_sampler_);
    bound.composite->write_storage_image(16, *output_);
    // Second-generation indirect texels. While the bounce-2 lane is off the cache has no buffer, so
    // the first generation is bound instead; the params then carry a zero gain and the shader
    // returns that same buffer untouched, which keeps the lane-off image byte-identical.
    const rhi::Buffer* bounce2 = cache.bounce2_buffer();
    const rhi::Buffer* bounce2_source = bounce2 != nullptr ? bounce2 : cache.indirect_buffer();
    if (bounce2_source != nullptr) {
        bound.composite->write_storage_buffer(17, *bounce2_source, bounce2_source->size());
    }
    const rhi::Buffer* local_lights = cache.local_lights_buffer();
    if (local_lights != nullptr) {
        bound.composite->write_uniform_buffer(18, *local_lights, sizeof(GlintLocalLightsGpu));
    }

    const char* upstream = config.denoise ? "glint.surface_denoise" : "glint.surface_integrate";
    if (reflections) {
        if (config.hzb && hzb_pipeline_) {
            const std::array<TextureHandle, 1> hzb_reads = {inputs.depth};
            graph.add_compute_pass("glint.hzb_build", hzb_reads,
                                   std::span<const TextureHandle>(),
                                   [this](rhi::CommandList& commands) { record_hzb_build(commands); });
            graph.add_pass_dependency("glint.hzb_build", upstream);
        }
        const std::array<TextureHandle, 4> trace_reads = {inputs.depth, inputs.normals,
                                                          inputs.material, scene_history_handle};
        const std::array<TextureHandle, 1> trace_writes = {trace_handle};
        graph.add_compute_pass(
            "glint.reflection.trace", trace_reads, trace_writes,
            [this](rhi::CommandList& commands) { record_trace(commands); });
        graph.add_pass_dependency("glint.reflection.trace", upstream);
        if (config.hzb && hzb_pipeline_) {
            graph.add_pass_dependency("glint.reflection.trace", "glint.hzb_build");
        }
        if (clear_history) {
            graph.add_pass_dependency("glint.reflection.trace", "glint.reflection.clear_scene_history");
        }

        const std::array<TextureHandle, 4> denoise_reads = {trace_handle, reflection_history_handle,
                                                            inputs.depth, inputs.normals};
        const std::array<TextureHandle, 1> denoise_writes = {denoised_handle};
        graph.add_compute_pass(
            "glint.reflection.denoise", denoise_reads, denoise_writes,
            [this](rhi::CommandList& commands) { record_denoise(commands); });
        graph.add_pass_dependency("glint.reflection.denoise", "glint.reflection.trace");
        if (clear_history) {
            graph.add_pass_dependency("glint.reflection.denoise",
                                      "glint.reflection.clear_reflection_history");
        }
    }

    const std::array<TextureHandle, 5> composite_reads = {
        inputs.lit, reflections ? denoised_handle : scene_history_handle, inputs.depth,
        inputs.material, inputs.normals};
    const std::array<TextureHandle, 1> composite_writes = {output_handle};
    graph.add_compute_pass(
        "glint.reflection.composite", composite_reads, composite_writes,
        [this](rhi::CommandList& commands) { record_composite(commands); });
    if (reflections) {
        graph.add_pass_dependency("glint.reflection.composite", "glint.reflection.denoise");
    } else {
        graph.add_pass_dependency("glint.reflection.composite", upstream);
    }

    if (reflections) {
        // History copies run after their consumers. The scene history is the lit image before
        // this frame's specular composite; the reflection history is the denoised half-res trace.
        graph.add_copy_pass("glint.reflection.scene_history", inputs.lit, scene_history_handle);
        graph.add_pass_dependency("glint.reflection.scene_history", "glint.reflection.trace");
        graph.add_copy_pass("glint.reflection.history", denoised_handle, reflection_history_handle);
        graph.add_pass_dependency("glint.reflection.history", "glint.reflection.denoise");
        // The history copies only feed the next frame. Declaring them as side effects keeps their
        // writers alive and after this frame's trace/denoise even when no later pass samples them.
        graph.add_side_effect(scene_history_handle);
        graph.add_side_effect(reflection_history_handle);
    }
    return output_handle;
}

} // namespace whale::renderer
