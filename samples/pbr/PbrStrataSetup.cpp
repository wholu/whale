#include "PbrStrataSetup.h"

#include "PbrSampleUtils.h"
#include "whale/core/Log.h"

namespace whale::pbr_sample {

void StrataSetup::build(rhi::Device& device, const std::filesystem::path& shader_dir, const Options& options,
                        bool strata_requested, bool bindless_active) {
    enabled = strata_requested;
    if (enabled) {
        spirv = read_binary_file(shader_dir / "strata_cull.comp.spv");
        if (spirv.empty()) {
            WHALE_LOG_WARN("app",
                           "--strata requested but strata_cull.comp.spv is missing; using the mesh path");
            enabled = false;
        }
    }

    // v2 adds a bindless page pipeline, but the combined
    // --bindless + --strata-geometry-pages configuration still crashes at
    // teardown; keep the guard until that is diagnosed.
    geometry_enabled = enabled && options.strata_geometry_pages;
    if (enabled && options.strata_geometry_pages && bindless_active) {
        WHALE_LOG_WARN("bindless",
                       "--strata-geometry-pages needs the per-material path; using the flat mesh path");
    }
    if (geometry_enabled) {
        geometry_args_spirv = read_binary_file(shader_dir / "strata_geometry_args.comp.spv");
        const rhi::DescriptorBinding geometry_bindings[] = {
            {renderer::strata::kStrataGeometryBindingPool, rhi::DescriptorType::StorageBuffer,
             rhi::ShaderStage::Vertex},
            {renderer::strata::kStrataGeometryBindingPageTable, rhi::DescriptorType::StorageBuffer,
             rhi::ShaderStage::Vertex},
            {renderer::strata::kStrataGeometryBindingClusters, rhi::DescriptorType::StorageBuffer,
             rhi::ShaderStage::Vertex},
            {renderer::strata::kStrataGeometryBindingVisible, rhi::DescriptorType::StorageBuffer,
             rhi::ShaderStage::Vertex},
            {renderer::strata::kStrataGeometryBindingClusterOffsets, rhi::DescriptorType::StorageBuffer,
             rhi::ShaderStage::Vertex},
            {renderer::strata::kStrataGeometryBindingSlotTable, rhi::DescriptorType::StorageBuffer,
             rhi::ShaderStage::Vertex},
            {renderer::strata::kStrataGeometryBindingInstanceModels, rhi::DescriptorType::StorageBuffer,
             rhi::ShaderStage::Vertex},
        };
        geometry_layout = device.create_descriptor_set_layout(
            {geometry_bindings, renderer::strata::kStrataGeometryBindingCount});
        if (geometry_args_spirv.empty() || !geometry_layout) {
            WHALE_LOG_WARN("app", "--strata-geometry-pages shaders missing; using the flat mesh path");
            geometry_enabled = false;
        }
    }

    // Every Strata culler binds the same two slot buffers; the build pass fills slot N while frame N culls
    // against slot N-1. SSR can request the same pyramid with --ssr-hiz: it reads slot N (this frame's depth,
    // built earlier in the same submission) and does not allocate one of its own.
    wants_depth_pyramid =
        (enabled && options.strata_hzb) || (options.ssr && options.ssr_hiz) || options.scene_cull;
    if (wants_depth_pyramid) {
        renderer::strata::StrataHzbBuildOptions hzb_options;
        hzb_options.half_mip0 = options.strata_hzb_half;
        if (hzb_pass.create(device, shader_dir / "strata_hzb_build.comp.spv", device.width(), device.height(),
                            hzb_options)) {
            hzb_enabled = true;
        } else {
            WHALE_LOG_WARN("app", "depth pyramid is unavailable; Strata occlusion and SSR Hi-Z stay off");
        }
    }
    // `hzb_enabled` only means the pyramid exists (SSR may consume it). Strata occlusion and repair are a
    // separate opt-in so --ssr-hiz does not silently change the Strata path.
    hzb_occlusion = hzb_enabled && enabled && options.strata_hzb;
    repair_enabled = hzb_occlusion && options.strata_hzb_repair;
}

} // namespace whale::pbr_sample
