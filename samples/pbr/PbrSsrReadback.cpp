#include "PbrSsrReadback.h"

#include "whale/core/Log.h"

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <system_error>
#include <vector>

namespace whale::pbr_sample {

whale::u32 texture_bytes_per_pixel(whale::rhi::TextureFormat format) {
    using whale::rhi::TextureFormat;
    switch (format) {
    case TextureFormat::Rgba16Float:
        return 8;
    case TextureFormat::Rg16Float:
    case TextureFormat::Rgba8Srgb:
    case TextureFormat::Rgba8Unorm:
    case TextureFormat::R32Float:
    case TextureFormat::Depth32Float:
        return 4;
    default:
        return 0;
    }
}

bool write_binary_file(const std::filesystem::path& path, std::span<const whale::u8> bytes) {
    std::ofstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    return file.good();
}

bool capture_ssr_readback(whale::rhi::Device& device, const std::filesystem::path& directory,
                          const whale::renderer::SsrSettings& settings,
                          const whale::renderer::ScreenSpaceView& view,
                          const SsrReadbackFrame& frame) {
    struct Job {
        Job(const whale::rhi::Texture* source, const char* label) : texture(source), name(label) {}
        const whale::rhi::Texture* texture = nullptr;
        const char* name = nullptr;
        std::unique_ptr<whale::rhi::Buffer> staging;
        whale::u64 bytes = 0;
    };
    Job jobs[] = {
        {frame.scene, "scene.rgba16f"},
        {frame.depth, "depth.f32"},
        {frame.normals, "normal.rgba16f"},
        {frame.material, "material.rgba8"},
        {frame.velocity, "velocity.rg16f"},
        {frame.trace, "trace.rgba16f"},
        {frame.classification, "class.rgba8"},
        {frame.resolve_input, "resolve_input.rgba16f"},
        {frame.history_read, "history_read.rgba16f"},
        {frame.history_write, "history_write.rgba16f"},
        {frame.reflection, "reflection.rgba16f"},
    };
    if (frame.depth == nullptr || frame.trace == nullptr || frame.resolve_input == nullptr ||
        frame.reflection == nullptr) {
        WHALE_LOG_ERROR("app", "SSR readback: missing required depth/trace/resolve target");
        return false;
    }
    std::error_code error_code;
    std::filesystem::create_directories(directory, error_code);
    if (error_code) {
        WHALE_LOG_ERROR("app", "SSR readback: cannot create {}", directory.string());
        return false;
    }

    std::vector<Job*> copies;
    for (Job& job : jobs) {
        if (job.texture == nullptr) {
            continue;
        }
        const whale::u32 bpp = texture_bytes_per_pixel(job.texture->format());
        if (bpp == 0) {
            WHALE_LOG_WARN("app", "SSR readback: unsupported format for {}", job.name);
            continue;
        }
        job.bytes = static_cast<whale::u64>(job.texture->width()) * job.texture->height() * bpp;
        job.staging = device.create_buffer(nullptr, job.bytes, whale::rhi::BufferUsage::Staging);
        if (job.staging == nullptr) {
            WHALE_LOG_ERROR("app", "SSR readback: could not allocate staging for {}", job.name);
            return false;
        }
        copies.push_back(&job);
    }

    // The depth pyramid is an external storage buffer, so it is copied separately from the graph
    // textures. The dump is the exact raw (min, max) f32 pairs the shader reads on the Hi-Z path:
    // level 0 first, then each level packed with no padding, `ssr_hzb_level_offset()` texels per
    // level. A forced-linear readback still dumps the pyramid this frame built.
    whale::u64 hzb_bytes = 0;
    std::unique_ptr<whale::rhi::Buffer> hzb_staging;
    if (frame.hzb != nullptr && frame.hzb_layout.valid()) {
        const whale::u64 hzb_texels = whale::renderer::ssr_hzb_level_offset(
            frame.hzb_layout, frame.hzb_layout.level_count);
        hzb_bytes = hzb_texels * 2u * sizeof(whale::f32);
        if (frame.hzb->size() < hzb_bytes) {
            WHALE_LOG_ERROR("app", "SSR readback: HZB buffer is shorter than its layout");
            return false;
        }
        hzb_staging = device.create_buffer(nullptr, hzb_bytes, whale::rhi::BufferUsage::Staging);
        if (hzb_staging == nullptr) {
            WHALE_LOG_ERROR("app", "SSR readback: could not allocate staging for hzb.rg32f");
            return false;
        }
    }

    const bool submitted = device.submit_immediate([&](whale::rhi::CommandList& commands) {
        for (Job* job : copies) {
            auto* texture = const_cast<whale::rhi::Texture*>(job->texture);
            commands.transition(*texture, whale::rhi::TextureLayout::TransferSrc);
            commands.copy_texture_to_buffer(*texture, *job->staging);
        }
        if (hzb_staging != nullptr) {
            // The pyramid producer wrote this buffer; the trace either read it or (forced-linear)
            // skipped it. TransferRead is valid from the producer's ShaderWrite in both cases.
            commands.buffer_barrier(*frame.hzb, whale::rhi::BufferAccess::ShaderWrite,
                                    whale::rhi::BufferAccess::TransferRead);
            commands.copy_buffer(*frame.hzb, *hzb_staging, hzb_bytes);
            commands.buffer_barrier(*hzb_staging, whale::rhi::BufferAccess::TransferWrite,
                                    whale::rhi::BufferAccess::HostRead);
        }
    });
    if (!submitted) {
        WHALE_LOG_ERROR("app", "SSR readback: staging submission failed");
        return false;
    }
    for (Job* job : copies) {
        std::vector<whale::u8> bytes(static_cast<whale::usize>(job->bytes));
        if (!job->staging->read(bytes.data(), job->bytes) ||
            !write_binary_file(directory / job->name, bytes)) {
            WHALE_LOG_ERROR("app", "SSR readback: could not write {}", job->name);
            return false;
        }
    }
    if (hzb_staging != nullptr) {
        std::vector<whale::u8> bytes(static_cast<whale::usize>(hzb_bytes));
        if (!hzb_staging->read(bytes.data(), hzb_bytes) ||
            !write_binary_file(directory / "hzb.rg32f", bytes)) {
            WHALE_LOG_ERROR("app", "SSR readback: could not write hzb.rg32f");
            return false;
        }
    }

    std::ofstream meta(directory / "meta.txt");
    if (!meta) {
        WHALE_LOG_ERROR("app", "SSR readback: cannot write meta.txt");
        return false;
    }
    meta << std::setprecision(9);
    meta << "version 1\n";
    meta << "width " << (frame.depth != nullptr ? frame.depth->width() : 0u) << '\n';
    meta << "height " << (frame.depth != nullptr ? frame.depth->height() : 0u) << '\n';
    meta << "frame_index " << frame.frame_index << '\n';
    meta << "temporal " << (frame.temporal ? 1 : 0) << '\n';
    meta << "frame_reset " << (frame.frame_reset ? 1 : 0) << '\n';
    meta << "has_normals " << (frame.has_normals ? 1 : 0) << '\n';
    meta << "has_material " << (frame.has_material ? 1 : 0) << '\n';
    meta << "normals_encoded " << (frame.normals_encoded ? 1 : 0) << '\n';
    meta << "history_read_slot " << frame.history_read_slot << '\n';
    meta << "history_write_slot " << frame.history_write_slot << '\n';
    if (frame.temporal) {
        // Additive key: non-temporal single-frame dumps stay byte-identical to the earlier layout.
        meta << "trace_jitter " << frame.trace_jitter.x << ' ' << frame.trace_jitter.y << '\n';
    }
    meta << "hzb_present " << (frame.hzb != nullptr && frame.hzb_layout.valid() ? 1 : 0) << '\n';
    if (frame.hzb != nullptr && frame.hzb_layout.valid()) {
        meta << "hzb_levels " << frame.hzb_layout.level_count << '\n';
        meta << "hzb_mip0_width " << frame.hzb_layout.mip0_width << '\n';
        meta << "hzb_mip0_height " << frame.hzb_layout.mip0_height << '\n';
        meta << "hzb_half_mip0 " << (frame.hzb_layout.half_mip0 ? 1 : 0) << '\n';
        meta << "hzb_slot " << frame.hzb_slot << '\n';
        meta << "hzb_slot_count " << frame.hzb_slot_count << '\n';
        meta << "hzb_bytes " << hzb_bytes << '\n';
        meta << "hzb_build_ready " << (frame.hzb_build_ready ? 1 : 0) << '\n';
        meta << "hzb_trace_active " << (frame.hzb_trace_active ? 1 : 0) << '\n';
    }
    meta << "near_plane " << view.near_plane << '\n';
    meta << "far_plane " << view.far_plane << '\n';
    meta << "steps " << settings.steps << '\n';
    meta << "refine_steps " << settings.refine_steps << '\n';
    meta << "max_distance " << settings.max_distance << '\n';
    meta << "thickness " << settings.thickness << '\n';
    meta << "max_roughness " << settings.max_roughness << '\n';
    meta << "material_roughness " << settings.material_roughness << '\n';
    meta << "edge_fade " << settings.edge_fade << '\n';
    meta << "distance_fade " << settings.distance_fade << '\n';
    meta << "intensity " << settings.intensity << '\n';
    meta << "resolve_depth_threshold " << settings.resolve_depth_threshold << '\n';
    meta << "hiz_enabled " << (settings.hiz_enabled ? 1 : 0) << '\n';
    meta << "hiz_start_level " << settings.hiz_start_level << '\n';
    meta << "hiz_max_cells " << settings.hiz_max_cells << '\n';
    meta << "cone_enabled " << (settings.cone_enabled ? 1 : 0) << '\n';
    meta << "cone_planar_depth_range " << settings.cone_planar_depth_range << '\n';
    meta << "cone_planar_normal_coherence " << settings.cone_planar_normal_coherence << '\n';
    meta << "cone_planar_max_velocity " << settings.cone_planar_max_velocity << '\n';
    meta << "cone_sky_fraction " << settings.cone_sky_fraction << '\n';
    meta << "cone_planar_step_scale " << settings.cone_planar_step_scale << '\n';
    meta << "cone_base_radius " << settings.cone_base_radius << '\n';
    meta << "cone_roughness_radius " << settings.cone_roughness_radius << '\n';
    meta << "cone_distance_radius " << settings.cone_distance_radius << '\n';
    meta << "cone_thickness_scale " << settings.cone_thickness_scale << '\n';
    meta << "temporal_history_alpha " << settings.temporal.history_alpha << '\n';
    meta << "temporal_roughness_boost " << settings.temporal.roughness_boost << '\n';
    meta << "temporal_clamp_scale " << settings.temporal.clamp_scale << '\n';
    meta << "temporal_depth_rejection " << settings.temporal.depth_rejection << '\n';
    meta << "temporal_normal_rejection " << settings.temporal.normal_rejection << '\n';
    meta << "temporal_roughness_rejection " << settings.temporal.roughness_rejection << '\n';
    meta << "temporal_max_velocity " << settings.temporal.max_velocity << '\n';
    meta << "view";
    for (whale::u32 index = 0; index < 16; ++index) {
        meta << ' ' << view.view.m[index];
    }
    meta << "\nprojection";
    for (whale::u32 index = 0; index < 16; ++index) {
        meta << ' ' << view.projection.m[index];
    }
    meta << '\n';
    if (!meta.good()) {
        WHALE_LOG_ERROR("app", "SSR readback: meta.txt write failed");
        return false;
    }
    WHALE_LOG_INFO("app", "SSR readback: wrote {} x {} frame {} (temporal {}, hzb {}) to {}",
                 frame.depth->width(), frame.depth->height(), frame.frame_index,
                 frame.temporal ? "on" : "off",
                 frame.hzb != nullptr ? "on" : "off", directory.string());
    return true;
}

// Multi-frame readback index. Each captured frame keeps the single-frame file layout in its own
// `frame_<index>/` subdirectory; this file names them in capture order so the test does not depend
// on directory enumeration order. Only written when --ssr-readback-frames > 1.
bool write_ssr_readback_index(const std::filesystem::path& directory,
                              std::span<const SsrReadbackFrameEntry> entries) {
    std::ofstream index(directory / "multiframe.txt");
    if (!index) {
        return false;
    }
    index << "version 1\n";
    index << "count " << entries.size() << '\n';
    for (whale::usize entry = 0; entry < entries.size(); ++entry) {
        index << "entry " << entry << ' ' << entries[entry].directory << ' '
              << entries[entry].frame_index << '\n';
    }
    return index.good();
}

} // namespace whale::pbr_sample
