// `--strata-sw` setup. See PbrStrataSoftware.h for why it is a separate module.

#include "PbrStrataSoftware.h"

#include "PbrMeshes.h"
#include "whale/core/Log.h"

#include <algorithm>
#include <chrono>
#include <string>

namespace whale::pbr_sample {

StrataSoftwareResult setup_strata_software(const StrataSoftwareInputs& inputs,
                                           StrataSoftwareGeometry& geometry) {
    StrataSoftwareResult result;
    bool gbuffer = inputs.gbuffer_enabled && inputs.fixture.ready;
    if (inputs.gbuffer_enabled && !inputs.fixture.ready) {
        WHALE_LOG_WARN("app", "Strata visibility GBuffer fixture unavailable; using the preview");
    }
    u32 sw_width = inputs.options.strata_sw_width != 0u ? inputs.options.strata_sw_width : inputs.device.width();
    u32 sw_height = inputs.options.strata_sw_height != 0u ? inputs.options.strata_sw_height : inputs.device.height();
    if (gbuffer) {
        // One visibility pixel per GBuffer pixel: the resolve is a fullscreen fragment pass
        // with no resampling.
        if (sw_width != inputs.scene_width || sw_height != inputs.scene_height) {
            WHALE_LOG_INFO("strata", "visibility GBuffer uses the scene extent {}x{} (requested {}x{})",
                           inputs.scene_width, inputs.scene_height, sw_width, sw_height);
        }
        sw_width = inputs.scene_width;
        sw_height = inputs.scene_height;
    }
    renderer::strata::StrataSwPassDesc sw_desc;
    sw_desc.width = sw_width;
    sw_desc.height = sw_height;
    sw_desc.frame_slots = inputs.device.frames_in_flight();
    sw_desc.resolve_mode = inputs.options.strata_sw_mode;
    sw_desc.gbuffer = gbuffer;
    if (inputs.pass.create(inputs.device, inputs.paths.shaders, sw_desc)) {
        Mat4 sw_view_projection = Mat4::identity();
        if (gbuffer) {
            // Upload the same CPU payloads the mesh material used. The returned slots are
            // descriptor-array indices; the CPU reference keeps list indices 0..3.
            std::vector<u32> sw_texture_slots;
            if (inputs.fixture_textures.cpu.size() == 4u) {
                if (!inputs.pass.set_textures(inputs.fixture_textures.cpu, &sw_texture_slots)) {
                    WHALE_LOG_WARN("app", "Strata visibility texture upload failed; using the "
                                          "constant material factors");
                }
            }
            geometry.materials.clear();
            renderer::strata::StrataSwMaterial material;
            material.base_color = {0.55f, 0.42f, 0.30f, 1.0f};
            material.params = {0.10f, 0.55f, 1.0f, 1.0f};
            material.flags = renderer::strata::kStrataSwMaterialNormalMap |
                             renderer::strata::kStrataSwMaterialOcclusion;
            if (!inputs.options.strata_sw_skin) {
                material.flags |= renderer::strata::kStrataSwMaterialAlphaMask;
            }
            material.alpha_cutoff = 0.5f;
            material.gbuffer_flags = 0u;
            material.normal_scale = 1.0f;
            material.occlusion_strength = 1.0f;
            if (sw_texture_slots.size() == 4u) {
                material.albedo_texture = sw_texture_slots[0];
                material.normal_texture = sw_texture_slots[1];
                material.orm_texture = sw_texture_slots[2];
                material.alpha_texture = sw_texture_slots[3];
            }
            geometry.materials.push_back(material);
            geometry.cpu_materials.clear();
            renderer::strata::StrataSwMaterial cpu_material = material;
            const bool has_cpu_textures = inputs.fixture_textures.cpu.size() == 4u;
            cpu_material.albedo_texture = has_cpu_textures ? 0u : renderer::strata::kStrataSwNoTexture;
            cpu_material.normal_texture = has_cpu_textures ? 1u : renderer::strata::kStrataSwNoTexture;
            cpu_material.orm_texture = has_cpu_textures ? 2u : renderer::strata::kStrataSwNoTexture;
            cpu_material.alpha_texture = has_cpu_textures ? 3u : renderer::strata::kStrataSwNoTexture;
            geometry.cpu_materials.push_back(cpu_material);
            std::string error;
            renderer::strata::StrataSwGeometryStats geometry_stats;
            geometry.triangles.clear();
            geometry.palettes.clear();
            if (inputs.options.strata_sw_skin) {
                // Same bind vertices/indices the mesh path draws, with the two-bone weights and
                // the item's world-position offset. One palette index is shared by every
                // triangle; the palette table is uploaded once.
                build_strata_sw_skin_triangles(inputs.fixture.vertices, inputs.fixture.indices,
                                               geometry.triangles);
                geometry_stats.triangles = static_cast<u32>(geometry.triangles.size());
                geometry.palettes.push_back(strata_sw_ab_visibility_palette());
                if (!inputs.pass.set_skin_palettes(geometry.palettes)) {
                    WHALE_LOG_WARN("app", "Strata visibility skin palette upload failed");
                    geometry.triangles.clear();
                    gbuffer = false;
                }
            } else if (!renderer::strata::strata_sw_append_geometry_pages(
                           inputs.fixture.strata, inputs.fixture.pages, Mat4::identity(), geometry.materials,
                           geometry.triangles, &geometry_stats, &error)) {
                WHALE_LOG_WARN("app", "Strata visibility geometry decode failed: {}", error);
                geometry.triangles.clear();
                // Replacing the mesh GBuffer with an empty visibility image would render only
                // the clear values. Keep the mesh path instead.
                gbuffer = false;
            }
            sw_view_projection = inputs.view_projection;
            if (!inputs.pass.set_materials(geometry.materials)) {
                WHALE_LOG_WARN("app", "Strata visibility material upload failed");
                gbuffer = false;
            }
            WHALE_LOG_INFO("strata",
                           "visibility GBuffer: {} triangles from {} geometry pages "
                           "({} skipped){}",
                           geometry_stats.triangles, geometry_stats.pages,
                           geometry_stats.skipped_triangles,
                           inputs.options.strata_sw_skin ? ", skinned/WPO palette 1" : "");
        } else {
            const u32 cells_x = std::max(8u, sw_width / 27u);
            const u32 cells_y = std::max(8u, sw_height / 27u);
            geometry.triangles = renderer::strata::strata_sw_synthetic_scene(cells_x, cells_y, 3u, 8u);
        }
        if (!inputs.pass.set_triangles(geometry.triangles, sw_view_projection)) {
            WHALE_LOG_WARN("app", "--strata-sw triangle upload failed; using the raster path");
        } else {
            result.ready = true;
            result.gbuffer_active = gbuffer;
            renderer::strata::StrataSwView cpu_view;
            cpu_view.width = sw_width;
            cpu_view.height = sw_height;
            cpu_view.view_projection = sw_view_projection;
            const auto cpu_start = std::chrono::steady_clock::now();
            const renderer::strata::StrataSwImage cpu_image = renderer::strata::strata_sw_rasterize_cpu(
                geometry.triangles, cpu_view, geometry.cpu_materials, inputs.fixture_textures.cpu,
                geometry.palettes);
            const auto cpu_end = std::chrono::steady_clock::now();
            const f64 cpu_ms = std::chrono::duration<f64, std::milli>(cpu_end - cpu_start).count();
            u32 sw_cluster_count = 0;
            for (const auto& triangle : geometry.triangles) {
                sw_cluster_count = std::max(sw_cluster_count, triangle.cluster_id + 1u);
            }
            WHALE_LOG_INFO("strata",
                           "software raster {}x{}: {} triangles ({} clusters), CPU reference "
                           "{} covered px, {} subpixel, {} alpha-cut, {:.2f} ms; visibility "
                           "{:.2f} MB",
                           sw_width, sw_height, static_cast<u32>(geometry.triangles.size()),
                           sw_cluster_count, cpu_image.stats.covered, cpu_image.stats.subpixel,
                           cpu_image.stats.alpha_discarded, cpu_ms,
                           static_cast<double>(inputs.pass.visibility_bytes()) / (1024.0 * 1024.0));
            if (gbuffer) {
                const renderer::strata::StrataSwGbuffer cpu_gbuffer =
                    renderer::strata::strata_sw_resolve_gbuffer_cpu(
                        cpu_image, geometry.triangles, geometry.cpu_materials, cpu_view,
                        inputs.fixture_textures.cpu, geometry.palettes);
                WHALE_LOG_INFO("strata",
                               "visibility GBuffer CPU resolve: {} covered, {} empty, "
                               "{} missing triangle, {} missing material, {} subpixel; "
                               "{} textured, {} missing albedo, {} normal, {} ORM",
                               cpu_gbuffer.stats.covered, cpu_gbuffer.stats.empty,
                               cpu_gbuffer.stats.missing_triangle, cpu_gbuffer.stats.missing_material,
                               cpu_gbuffer.stats.subpixel, cpu_gbuffer.stats.textured,
                               cpu_gbuffer.stats.missing_albedo, cpu_gbuffer.stats.missing_normal,
                               cpu_gbuffer.stats.missing_orm);
            }
        }
    } else {
        WHALE_LOG_WARN("app", "--strata-sw is unavailable; using the raster path");
    }
    return result;
}

} // namespace whale::pbr_sample
