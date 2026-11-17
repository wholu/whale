#include "whale/renderer/VolumetricFog.h"

#include "whale/core/Log.h"
#include "whale/renderer/LightDirection.h"

#include <algorithm>
#include <fstream>
#include <span>
#include <utility>
#include <vector>

namespace whale::renderer {
namespace {

// std140 layout shared with shaders/glsl/volumetric_fog.comp and shaders/glsl/fog_composite.frag.
struct FogUniforms {
    Vec4 camera_position;
    Vec4 camera_forward;
    Vec4 camera_right;
    Vec4 camera_up;
    Vec4 sun_direction;
    Vec4 sun_color;
    Vec4 fog_params;
    Vec4 fog_scatter;
    Vec4 grid;
    Vec4 atlas;
    Vec4 misc;
    Vec4 local_fog_params;  // tile pixel size, tiles x, tiles y, max per tile
    Vec4 local_fog_misc;    // global start, enabled, max density, record count
    Vec4 filter;  // x froxel filtering quality, yzw reserved
};
static_assert(sizeof(FogUniforms) == 224, "FogUniforms must match std140");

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

std::unique_ptr<rhi::Pipeline> make_composite_pipeline(rhi::Device& device, const std::vector<u8>& vertex,
                                                       const std::vector<u8>& fragment,
                                                       std::span<const rhi::DescriptorSetLayout*> layouts) {
    rhi::PipelineDesc desc;
    desc.vertex_spirv = vertex;
    desc.fragment_spirv = fragment;
    desc.descriptor_layouts = layouts;
    desc.vertex_stride = 0;
    desc.depth_test = false;
    desc.depth_write = false;
    desc.cull_back_faces = false;
    desc.use_swapchain_format = false;
    desc.color_format = rhi::TextureFormat::Rgba16Float;
    desc.depth_attachment = false;
    desc.color_attachment_count = 1;
    return device.create_pipeline(desc);
}

} // namespace

Vec3 fog_sun_direction(const Vec3& direction) { return safe_light_direction(direction); }

VolumetricFogPass::VolumetricFogPass() = default;
VolumetricFogPass::~VolumetricFogPass() = default;

void VolumetricFogPass::destroy() {
    compute_pipeline_.reset();
    composite_pipeline_.reset();
    for (auto& set : composite_sets_) {
        set.reset();
    }
    for (auto& set : compute_sets_) {
        set.reset();
    }
    for (auto& buffer : uniforms_) {
        buffer.reset();
    }
    for (auto& buffer : local_fog_records_) {
        buffer.reset();
    }
    for (auto& buffer : local_fog_tiles_) {
        buffer.reset();
    }
    composite_layout_.reset();
    compute_layout_.reset();
    sampler_.reset();
    atlas_.reset();
}

bool VolumetricFogPass::create(rhi::Device& device, const std::filesystem::path& shader_directory,
                               const FroxelGrid& grid, std::string* error) {
    grid_ = grid;
    if (!grid_.valid()) {
        set_error(error, "invalid froxel grid");
        return false;
    }

    const std::vector<u8> vertex = read_binary_file(shader_directory / "fullscreen.vert.spv");
    const std::vector<u8> composite_code = read_binary_file(shader_directory / "fog_composite.frag.spv");
    const std::vector<u8> compute_code = read_binary_file(shader_directory / "volumetric_fog.comp.spv");
    if (vertex.empty() || composite_code.empty()) {
        set_error(error, "failed to read fog shader modules from " + shader_directory.string());
        return false;
    }

    rhi::SamplerDesc sampler_desc;
    sampler_desc.linear = true;
    sampler_desc.repeat = false;
    sampler_desc.mip_linear = false;
    sampler_ = device.create_sampler(sampler_desc);
    if (!sampler_) {
        set_error(error, "failed to create the fog sampler");
        return false;
    }

    // Storage-image support is capability gated: the composite always works, the volume only
    // when RGBA16F can be written from a compute shader (create_texture validates the format).
    const bool compute_capable = device.capabilities().compute;
    if (compute_capable) {
        rhi::TextureDesc atlas_desc;
        atlas_desc.width = grid_.atlas_width();
        atlas_desc.height = grid_.atlas_height();
        atlas_desc.format = rhi::TextureFormat::Rgba16Float;
        atlas_desc.usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled;
        atlas_desc.name = "volumetric_fog_atlas";
        atlas_ = device.create_texture(atlas_desc);
    }
    if (!atlas_) {
        rhi::TextureDesc fallback_desc;
        fallback_desc.width = 1;
        fallback_desc.height = 1;
        fallback_desc.format = rhi::TextureFormat::Rgba16Float;
        fallback_desc.usage = rhi::TextureUsage::Sampled;
        fallback_desc.name = "volumetric_fog_fallback";
        atlas_ = device.create_texture(fallback_desc);
        if (!atlas_) {
            set_error(error, "failed to allocate the fog atlas");
            return false;
        }
        WHALE_LOG_WARN("renderer", "volumetric fog disabled: RGBA16F storage images are unavailable; using "
                                 "analytic height fog");
    }

    static const rhi::DescriptorBinding compute_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageImage, rhi::ShaderStage::Compute},
        {2, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {3, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    static const rhi::DescriptorBinding composite_bindings[] = {
        {0, rhi::DescriptorType::UniformBuffer, rhi::ShaderStage::Fragment},
        {1, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {2, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
        {3, rhi::DescriptorType::CombinedImageSampler, rhi::ShaderStage::Fragment},
    };
    composite_layout_ = device.create_descriptor_set_layout(composite_bindings);
    if (!composite_layout_) {
        set_error(error, "failed to create the fog descriptor layout");
        return false;
    }

    if (atlas_ != nullptr && atlas_->width() == grid_.atlas_width() && !compute_code.empty()) {
        compute_layout_ = device.create_descriptor_set_layout(compute_bindings);
        if (compute_layout_) {
            const rhi::DescriptorSetLayout* layouts[] = {compute_layout_.get()};
            rhi::ComputePipelineDesc desc;
            desc.spirv = compute_code;
            desc.descriptor_layouts = layouts;
            desc.name = "volumetric-fog";
            compute_pipeline_ = device.create_compute_pipeline(desc);
        }
        if (compute_pipeline_ == nullptr) {
            WHALE_LOG_WARN("renderer",
                         "volumetric fog compute pipeline unavailable; using analytic height fog");
        }
    }

    {
        const rhi::DescriptorSetLayout* layouts[] = {composite_layout_.get()};
        composite_pipeline_ = make_composite_pipeline(device, vertex, composite_code, layouts);
        if (!composite_pipeline_) {
            set_error(error, "failed to create the fog composite pipeline");
            return false;
        }
    }

    for (u32 frame = 0; frame < device.frames_in_flight(); ++frame) {
        uniforms_[frame] = device.create_buffer(nullptr, sizeof(FogUniforms), rhi::BufferUsage::Uniform);
        composite_sets_[frame] = device.create_descriptor_set(*composite_layout_);
        if (!uniforms_[frame] || !composite_sets_[frame]) {
            set_error(error, "failed to create fog per-frame resources");
            return false;
        }
        composite_sets_[frame]->write_uniform_buffer(0, *uniforms_[frame], sizeof(FogUniforms));
    }

    if (volumetric_supported()) {

        // 256 view volumes;. The process-wide local-fog capacity config
        // is the opt-in knob here (VolumetricFogPass::create has no extra parameter). The default
        // config produces the original 16-record / 4608-word allocations byte-for-byte. The froxel
        // shader reads both arrays as runtime-sized and bounds-checks indices, so no shader edit
        // is needed for the larger storage.
        const local_fog::CapacityConfig capacity = local_fog::capacity_config();
        const bool high_capacity = capacity.max_volumes > local_fog::kMaxVolumes ||
                                   capacity.max_per_tile > local_fog::kMaxVolumesPerTile;
        const usize record_capacity =
            high_capacity ? local_fog::kHighCapacityMaxVolumes : local_fog::kMaxVolumes;
        const usize tile_word_capacity =
            static_cast<usize>(local_fog::kMaxTiles) *
            (1u + (high_capacity ? local_fog::kHighCapacityMaxPerTile : local_fog::kMaxVolumesPerTile));
        const std::vector<u8> zero_records(record_capacity * sizeof(local_fog::Record), 0u);
        const std::vector<u8> zero_tiles(tile_word_capacity * sizeof(u32), 0u);
        for (u32 frame = 0; frame < device.frames_in_flight(); ++frame) {
            // Host-visible storage: the CPU rewrites both lists every frame through
            // Buffer::write(); plain Storage is device-local and the write would silently fail.
            local_fog_records_[frame] = device.create_buffer(
                zero_records.data(), zero_records.size(), rhi::BufferUsage::StorageDynamic);
            local_fog_tiles_[frame] = device.create_buffer(
                zero_tiles.data(), zero_tiles.size(), rhi::BufferUsage::StorageDynamic);
            if (!local_fog_records_[frame] || !local_fog_tiles_[frame]) {
                set_error(error, "failed to create the local-fog storage buffers");
                return false;
            }
        }
        for (u32 frame = 0; frame < device.frames_in_flight(); ++frame) {
            compute_sets_[frame] = device.create_descriptor_set(*compute_layout_);
            if (!compute_sets_[frame]) {
                set_error(error, "failed to create fog compute descriptor sets");
                return false;
            }
            compute_sets_[frame]->write_uniform_buffer(0, *uniforms_[frame], sizeof(FogUniforms));
            compute_sets_[frame]->write_storage_image(1, *atlas_);
            compute_sets_[frame]->write_storage_buffer(2, *local_fog_records_[frame]);
            compute_sets_[frame]->write_storage_buffer(3, *local_fog_tiles_[frame]);
            composite_sets_[frame]->write_combined_image_sampler(2, *atlas_, *sampler_);
        }
    } else {
        for (u32 frame = 0; frame < device.frames_in_flight(); ++frame) {
            composite_sets_[frame]->write_combined_image_sampler(2, *atlas_, *sampler_);
        }
    }
    return true;
}

void VolumetricFogPass::set_targets(rhi::Device& device, rhi::Texture& depth, rhi::Texture& color) {
    (void)device;
    for (u32 frame = 0; frame < device.frames_in_flight(); ++frame) {
        if (!composite_sets_[frame]) {
            continue;
        }
        composite_sets_[frame]->write_combined_image_sampler(1, depth, *sampler_);
        composite_sets_[frame]->write_combined_image_sampler(2, *atlas_, *sampler_);
        composite_sets_[frame]->write_combined_image_sampler(3, color, *sampler_);
    }
}

void VolumetricFogPass::update(rhi::Device& device, u32 frame, const FogFrameParams& params,
                               const local_fog::View* local_fog) {
    (void)device;
    const u32 slot = frame % kFramesInFlight;
    if (!uniforms_[slot]) {
        return;
    }

    const Vec3 sun_direction = fog_sun_direction(params.sun.direction);
    FogUniforms uniforms{};
    uniforms.camera_position = Vec4(params.camera_position, params.time);
    uniforms.camera_forward = Vec4(params.camera_forward, params.near_plane);
    uniforms.camera_right = Vec4(params.camera_right, 0.0f);
    uniforms.camera_up = Vec4(params.camera_up, 0.0f);
    uniforms.sun_direction = Vec4(sun_direction, params.sun.illuminance);
    uniforms.sun_color = Vec4(params.sun.color, params.fog.anisotropy);
    uniforms.fog_params =
        Vec4(params.fog.density, params.fog.height_m, params.fog.max_distance_m, params.fog.start_m);
    uniforms.fog_scatter = Vec4(params.fog.albedo, params.fog.anisotropy);
    uniforms.grid = Vec4(static_cast<f32>(grid_.width), static_cast<f32>(grid_.height),
                         static_cast<f32>(grid_.slices), 0.035f);
    uniforms.atlas = Vec4(static_cast<f32>(grid_.tile_columns), static_cast<f32>(grid_.tile_rows),
                          static_cast<f32>(grid_.width), static_cast<f32>(grid_.height));
    const f32 mode = params.volumetric && volumetric_supported() ? 1.0f : 2.0f;
    uniforms.misc = Vec4(params.near_plane, params.far_plane, params.fog.ambient, mode);
    uniforms.local_fog_params =
        Vec4(static_cast<f32>(local_fog::kDefaultTilePixelSize), 0.0f, 0.0f,
             static_cast<f32>(local_fog::kMaxVolumesPerTile));
    uniforms.local_fog_misc =
        Vec4(local_fog::global_start_distance(params.local_fog_global_start), 0.0f,
             std::max(params.local_fog_max_density, 0.0f), 0.0f);
    // Froxel filtering quality. The default 0 is the original trilinear composite; the
    // cubic rungs are opt-in and clamped to the ladder the shader implements.
    uniforms.filter = Vec4(static_cast<f32>(fog_filtering_quality(params.filtering_quality)), 0.0f,
                           0.0f, 0.0f);
    if (local_fog != nullptr && !local_fog->empty() && params.volumetric &&
        local_fog_records_[slot] && local_fog_tiles_[slot]) {
        // Capacities come from the actual allocated buffers, so a pass created with the default
        // config rejects an oversized view instead of silently truncating the upload.
        const usize record_capacity = local_fog_records_[slot]->size() / sizeof(local_fog::Record);
        const usize tile_word_capacity = local_fog_tiles_[slot]->size() / sizeof(u32);
        const u64 tile_words = static_cast<u64>(local_fog->tiles_x) * local_fog->tiles_y *
                               (1u + local_fog->max_per_tile);
        if (local_fog->record_count > record_capacity || tile_words > tile_word_capacity) {
            WHALE_LOG_ERROR("renderer", "local fog view exceeds froxel storage; skipping upload");
        } else {
            uniforms.local_fog_params =
                Vec4(static_cast<f32>(local_fog->tile_pixel_size),
                     static_cast<f32>(local_fog->tiles_x), static_cast<f32>(local_fog->tiles_y),
                     static_cast<f32>(local_fog->max_per_tile));
            uniforms.local_fog_misc.y = 1.0f;
            uniforms.local_fog_misc.w = static_cast<f32>(local_fog->record_count);
            local_fog_records_[slot]->write(
                local_fog->records.data(),
                static_cast<u64>(local_fog->record_count) * sizeof(local_fog::Record));
            local_fog_tiles_[slot]->write(local_fog->tiles.data(), tile_words * sizeof(u32));
        }
    }
    uniforms_[slot]->write(&uniforms, sizeof(uniforms));
}

void VolumetricFogPass::record_volume(rhi::CommandList& commands, u32 frame) {
    if (!volumetric_supported()) {
        return;
    }
    const u32 slot = frame % kFramesInFlight;
    commands.bind_compute_pipeline(*compute_pipeline_);
    commands.bind_compute_descriptor_set(0, *compute_sets_[slot]);
    const u32 groups_x = (grid_.width + 7u) / 8u;
    const u32 groups_y = (grid_.height + 7u) / 8u;
    commands.dispatch(groups_x, groups_y, 1);
    commands.compute_to_graphics_barrier();
}

void VolumetricFogPass::record_composite(rhi::CommandList& commands, u32 frame) {
    const u32 slot = frame % kFramesInFlight;
    commands.bind_pipeline(*composite_pipeline_);
    commands.bind_descriptor_set(0, *composite_sets_[slot]);
    commands.draw(3);
}

} // namespace whale::renderer
