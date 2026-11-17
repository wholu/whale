#include "PbrPipelines.h"

#include "PbrSampleUtils.h"
#include "whale/core/Log.h"

#include <filesystem>

namespace whale::pbr_sample {

bool PipelineLibraries::load(const PipelineInputs& inputs) {
    strata_geometry_enabled = inputs.strata_geometry_enabled;
    const renderer::ShaderLibraryDesc& shader_desc = inputs.base_desc;
    if (!shaders.load(shader_desc)) {
        WHALE_LOG_ERROR("app", "failed to load PBR shaders");
        return false;
    }

    // Page-geometry vertex stage. It reuses the pbr fragment modules but reads
    // its inputs from the resident geometry pool at set 7, so it needs its own
    // pipeline layout with the culler's shared geometry set appended.
    // Separate library for the SKINNING permutation: a missing skinned module
    // cannot disable the static page path, and each library owns exactly one
    // vertex module (the fragment permutations are shared).
    // v2 opt-in: previous-frame palette permutation for skinned page velocity.
    // v2 opt-in: blend-enabled page pipeline for translucent Strata items.
    // VTEX page permutations. They reuse the existing pbr_vtex fragment modules
    // (VIRTUAL_TEXTURE=1, set 4) and add the page geometry vertex stage at set 7.
    // The static and skinned classes stay separate for the same reason as above.
    if (strata_geometry_enabled) {
        renderer::ShaderLibraryDesc page_desc = shader_desc;
        page_desc.vertex_path = inputs.paths.shaders / "strata_geometry.vert.spv";
        page_desc.skinned_vertex_path.clear();
        const rhi::DescriptorSetLayout* page_layouts[] = {
            inputs.layouts.camera_layout.get(), inputs.layouts.material_layout.get(),
            inputs.layouts.ibl_layout.get(),    inputs.layouts.shadow_receiver_layout.get(),
            inputs.layouts.empty_layout.get(),  inputs.layouts.empty_layout.get(),
            inputs.ambient_volume_layout,       inputs.strata_geometry_layout};
        page_desc.set_layouts = page_layouts;
        page_desc.attributes = {};
        page_desc.skinned_attributes = {};
        page_desc.vertex_stride = 0;
        page_desc.push_constant_size = 16;
        if (strata_page_shaders.load(page_desc)) {
            strata_page_shaders_ready = true;
            WHALE_LOG_INFO("strata", "geometry page vertex stage ready (set 7, quantized pool)");
        } else {
            WHALE_LOG_WARN("app", "failed to load the Strata page geometry vertex stage");
            strata_geometry_enabled = false;
        }
        if (inputs.options.strata_prev_palette) {
            renderer::ShaderLibraryDesc prev_desc = page_desc;
            prev_desc.vertex_path = inputs.paths.shaders / "strata_geometry_prev_palette.vert.spv";
            if (strata_page_prev_palette_shaders.load(prev_desc)) {
                strata_page_prev_palette_ready = true;
                WHALE_LOG_INFO("strata", "previous-palette page vertex stage ready (set 1 binding 7)");
            } else {
                WHALE_LOG_WARN("app", "previous-palette page vertex stage unavailable");
            }
        }
        if (inputs.options.strata_transparent_page && strata_page_shaders_ready) {
            const auto transparent_vertex =
                read_binary_file(inputs.paths.shaders / "strata_geometry.vert.spv");
            const auto transparent_fragment = read_binary_file(inputs.paths.shaders / "pbr.0.frag.spv");
            if (!transparent_vertex.empty() && !transparent_fragment.empty()) {
                const rhi::DescriptorSetLayout* transparent_layouts[] = {
                    inputs.layouts.camera_layout.get(), inputs.layouts.material_layout.get(),
                    inputs.layouts.ibl_layout.get(),    inputs.layouts.shadow_receiver_layout.get(),
                    inputs.layouts.empty_layout.get(),  inputs.layouts.empty_layout.get(),
                    inputs.ambient_volume_layout,       inputs.strata_geometry_layout};
                // Two variants, indexed by double-sidedness. uses
                // CM_None for two-sided bins and CM_CW otherwise; cull back faces for the
                // one-sided pipeline so translucent pages match every other page pipeline.
                for (u32 two_sided = 0; two_sided < 2; ++two_sided) {
                    rhi::PipelineDesc desc;
                    desc.vertex_spirv = transparent_vertex;
                    desc.fragment_spirv = transparent_fragment;
                    desc.attributes = {};
                    desc.descriptor_layouts = transparent_layouts;
                    desc.vertex_stride = 0;
                    desc.depth_test = true;
                    desc.depth_write = false;
                    desc.alpha_blend = true;
                    desc.blend_attachments = 0x1u; // keep the velocity target as a straight write
                    desc.use_swapchain_format = false;
                    desc.color_format = rhi::TextureFormat::Rgba16Float;
                    desc.color_format1 = rhi::TextureFormat::Rg16Float;
                    desc.color_attachment_count = 2u;
                    desc.depth_attachment = true;
                    desc.front_face_clockwise = true;
                    desc.cull_back_faces = (two_sided == 0u);
                    desc.push_constant_size = 16;
                    desc.debug_name = two_sided == 0u ? "strata_page_transparent_one_sided"
                                      : "strata_page_transparent_two_sided";
                    transparent_page_pipeline[two_sided] = device_.create_pipeline(desc);
                    transparent_page_ready[two_sided] = transparent_page_pipeline[two_sided] != nullptr;
                }
                if (transparent_page_ready[0] && transparent_page_ready[1]) {
                    WHALE_LOG_INFO("strata", "transparent page GBuffer permutations ready (alpha blend on "
                                             "color, straight velocity)");
                } else {
                    WHALE_LOG_WARN("app", "failed to create the transparent Strata page pipeline");
                }
            }
        }
        if (strata_geometry_enabled) {
            renderer::ShaderLibraryDesc skinned_desc = page_desc;
            skinned_desc.vertex_path = inputs.paths.shaders / "strata_geometry_skinned.vert.spv";
            if (strata_page_skinned_shaders.load(skinned_desc)) {
                strata_page_skinned_shaders_ready = true;
                WHALE_LOG_INFO("strata",
                               "geometry page skinned vertex stage ready (set 1 palette, set 7 pool)");
            } else {
                WHALE_LOG_WARN("app",
                               "skinned page vertex stage unavailable; skinned items keep the flat path");
            }
        }
        if (inputs.options.vtex && inputs.layouts.vtex_layout) {
            // Same pbr_vtex fragment modules as the flat VTEX library, laid out with the
            // runtime descriptor set at set 4 and the culler's geometry set appended at set 7.
            const rhi::DescriptorSetLayout* vtex_page_layouts[] = {
                inputs.layouts.camera_layout.get(), inputs.layouts.material_layout.get(),
                inputs.layouts.ibl_layout.get(),    inputs.layouts.shadow_receiver_layout.get(),
                inputs.layouts.vtex_layout.get(),   inputs.layouts.empty_layout.get(),
                inputs.ambient_volume_layout,       inputs.strata_geometry_layout};
            renderer::ShaderLibraryDesc vtex_page_desc = page_desc;
            vtex_page_desc.fragment_prefix = "pbr_vtex";
            vtex_page_desc.set_layouts = vtex_page_layouts;
            if (strata_page_vtex_shaders.load(vtex_page_desc)) {
                strata_page_vtex_ready = true;
                WHALE_LOG_INFO("strata",
                               "geometry page VTEX vertex stage ready (set 4 VTEX, set 7 quantized pool)");
            } else {
                WHALE_LOG_WARN("app", "VTEX page vertex stage unavailable; VTEX items keep the flat path");
            }
            if (strata_page_vtex_ready) {
                renderer::ShaderLibraryDesc vtex_skinned_desc = vtex_page_desc;
                vtex_skinned_desc.vertex_path = inputs.paths.shaders / "strata_geometry_skinned.vert.spv";
                if (strata_page_skinned_vtex_shaders.load(vtex_skinned_desc)) {
                    strata_page_skinned_vtex_ready = true;
                    WHALE_LOG_INFO("strata", "geometry page skinned VTEX vertex stage ready (set 1 palette, "
                                             "set 4 VTEX, set 7 pool)");
                } else {
                    WHALE_LOG_WARN("app", "skinned VTEX page vertex stage unavailable; skinned VTEX items "
                                          "keep the flat path");
                }
            }
        }
    }

    // Bindless material texture permutation. Same vertex modules, fragment modules compiled with
    // the shared array and set 5. UMBRA replaces set 3, VTEX owns set 4, and the combined
    // permutation keeps both extra sets live; the GPU skin cache remains the unsupported case.
    if (inputs.bindless_active) {
        renderer::ShaderLibraryDesc bindless_shader_desc = shader_desc;
        bindless_shader_desc.fragment_directory = inputs.paths.shaders / "bindless";
        // When VTEX is active the non-VTEX bindless layouts also declare the VTEX layout at
        // set 4, so all bindless forward pipeline layouts are compatible and the array set
        // bound at 5 survives a switch between VTEX and non-VTEX draws.
        const rhi::DescriptorSetLayout* bindless_set4 = inputs.layouts.vtex_layout
                                                            ? inputs.layouts.vtex_layout.get()
                                                            : inputs.layouts.bindless_empty_layout.get();
        const rhi::DescriptorSetLayout* bindless_pbr_layouts[] = {
            inputs.layouts.camera_layout.get(),
            inputs.layouts.material_bindless_layout.get(),
            inputs.layouts.ibl_layout.get(),
            inputs.layouts.shadow_receiver_layout.get(),
            bindless_set4,
            inputs.bindless_layout,
            inputs.ambient_volume_layout};
        bindless_shader_desc.set_layouts = bindless_pbr_layouts;
        if (!bindless_shaders.load(bindless_shader_desc)) {
            WHALE_LOG_ERROR("app", "failed to load bindless PBR shaders");
            return false;
        }
    }

    // `--scene-cull` batch family: the bindless fragment permutations plus a per-item material table at
    // set 8, drawn through an instanced vertex module that forwards `gl_InstanceIndex` as the table row.
    // It is only ever drawn from the indirect path, so a failed load just leaves the flag inactive.
    if (inputs.options.scene_cull && inputs.bindless_active) {
        const rhi::DescriptorBinding material_table_binding[] = {
            {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Vertex},
        };
        scene_cull_material_layout = device_.create_descriptor_set_layout(material_table_binding);
        if (!scene_cull_material_layout) {
            WHALE_LOG_WARN("scene-cull", "material table layout creation failed");
        } else {
            // Set 8 is what the batch fragment reads, so the layout list has to be long enough to reach
            // it: the bindless forward sets come first (0-6), then a spare, then the table.
            scene_cull_set_layouts = {
                inputs.layouts.camera_layout.get(),
                inputs.layouts.material_bindless_layout.get(),
                inputs.layouts.ibl_layout.get(),
                inputs.layouts.shadow_receiver_layout.get(),
                inputs.layouts.vtex_layout ? inputs.layouts.vtex_layout.get()
                                           : inputs.layouts.bindless_empty_layout.get(),
                inputs.bindless_layout,
                inputs.ambient_volume_layout,
                inputs.layouts.bindless_empty_layout.get(),
                &*scene_cull_material_layout,
            };
            renderer::ShaderLibraryDesc batch_desc = shader_desc;
            batch_desc.vertex_path = inputs.paths.shaders / "pbr_batch.vert.spv";
            batch_desc.instanced_vertex_path = inputs.paths.shaders / "pbr_batch.vert.spv";
            batch_desc.fragment_directory = inputs.paths.shaders / "batch";
            batch_desc.fragment_prefix = "pbr";
            batch_desc.set_layouts = scene_cull_set_layouts;
            if (!scene_cull_shaders.load(batch_desc)) {
                WHALE_LOG_WARN("scene-cull", "batch shader modules failed to load; keeping per-item draws");
            }
        }
    }

    // UMBRA receiver permutation: identical vertex modules, fragments compiled with the paged
    // atlas includes into shaders/umbra, and set 3 replaced by the UMBRA descriptor layout.
    if (inputs.umbra_active) {
        renderer::ShaderLibraryDesc umbra_shader_desc = shader_desc;
        umbra_shader_desc.fragment_directory = inputs.paths.shaders / "umbra";
        const rhi::DescriptorSetLayout* umbra_pbr_layouts[] = {
            inputs.layouts.camera_layout.get(), inputs.layouts.material_layout.get(),
            inputs.layouts.ibl_layout.get(),    inputs.umbra_receiver_layout,
            inputs.layouts.empty_layout.get(),  inputs.layouts.empty_layout.get(),
            inputs.ambient_volume_layout};
        umbra_shader_desc.set_layouts = umbra_pbr_layouts;
        if (!umbra_shaders.load(umbra_shader_desc)) {
            WHALE_LOG_ERROR("app", "failed to load UMBRA PBR shaders");
            return false;
        }
        // Bindless UMBRA: set 3 is the paged receiver, set 4 stays empty, set 5 is the
        // shared material array.
        if (inputs.bindless_active) {
            renderer::ShaderLibraryDesc bindless_umbra_desc = shader_desc;
            bindless_umbra_desc.fragment_directory = inputs.paths.shaders / "bindless_umbra";
            const rhi::DescriptorSetLayout* bindless_umbra_layouts[] = {
                inputs.layouts.camera_layout.get(),
                inputs.layouts.material_bindless_layout.get(),
                inputs.layouts.ibl_layout.get(),
                inputs.umbra_receiver_layout,
                inputs.layouts.vtex_layout ? inputs.layouts.vtex_layout.get()
                                           : inputs.layouts.bindless_empty_layout.get(),
                inputs.bindless_layout,
                inputs.ambient_volume_layout};
            bindless_umbra_desc.set_layouts = bindless_umbra_layouts;
            if (!bindless_umbra_shaders.load(bindless_umbra_desc)) {
                WHALE_LOG_ERROR("app", "failed to load bindless UMBRA PBR shaders");
                return false;
            }
        }
    }

    if (inputs.skin_cache_layout != nullptr) {
        renderer::ShaderLibraryDesc skin_shader_desc = shader_desc;
        skin_shader_desc.vertex_path = inputs.paths.shaders / "pbr_skincache.vert.spv";
        skin_shader_desc.skinned_vertex_path.clear();
        const rhi::DescriptorSetLayout* skin_pbr_layouts[] = {
            inputs.layouts.camera_layout.get(), inputs.layouts.material_layout.get(),
            inputs.layouts.ibl_layout.get(),    inputs.layouts.shadow_receiver_layout.get(),
            inputs.skin_cache_layout,           inputs.layouts.empty_layout.get(),
            inputs.ambient_volume_layout};
        skin_shader_desc.set_layouts = skin_pbr_layouts;
        if (!skin_shaders.load(skin_shader_desc)) {
            WHALE_LOG_ERROR("app", "failed to load the GPU skin cache PBR shaders");
            return false;
        }
        if (inputs.umbra_active) {
            renderer::ShaderLibraryDesc skin_umbra_desc = skin_shader_desc;
            skin_umbra_desc.fragment_directory = inputs.paths.shaders / "umbra";
            const rhi::DescriptorSetLayout* skin_umbra_layouts[] = {
                inputs.layouts.camera_layout.get(), inputs.layouts.material_layout.get(),
                inputs.layouts.ibl_layout.get(),    inputs.umbra_receiver_layout,
                inputs.skin_cache_layout,           inputs.layouts.empty_layout.get(),
                inputs.ambient_volume_layout};
            skin_umbra_desc.set_layouts = skin_umbra_layouts;
            if (!skin_umbra_shaders.load(skin_umbra_desc)) {
                WHALE_LOG_ERROR("app", "failed to load the GPU skin cache UMBRA shaders");
                return false;
            }
        }
    }

    // The virtual-texture family only exists when the feature is on: without a product there is no
    // set 4 to fill, and the bindless permutations would load a module reading an unbound set.
    if (inputs.options.vtex) {
        renderer::ShaderLibraryDesc vtex_desc = shader_desc;
        vtex_desc.fragment_prefix = "pbr_vtex";
        const rhi::DescriptorSetLayout* vtex_shader_layouts[] = {
            inputs.layouts.camera_layout.get(), inputs.layouts.material_layout.get(),
            inputs.layouts.ibl_layout.get(),    inputs.layouts.shadow_receiver_layout.get(),
            inputs.layouts.vtex_layout.get(),   inputs.layouts.empty_layout.get(),
            inputs.ambient_volume_layout};
        vtex_desc.set_layouts = vtex_shader_layouts;
        if (!vtex_shaders.load(vtex_desc)) {
            WHALE_LOG_ERROR("app", "failed to load the virtual-textured PBR shaders");
            return false;
        }
        if (inputs.umbra_active) {
            // The non-bindless VTEX+UMBRA reference family. Same VTEX set 4, paged receiver at 3.
            renderer::ShaderLibraryDesc vtex_umbra_desc = vtex_desc;
            vtex_umbra_desc.fragment_prefix = "pbr_vtex_umbra";
            const rhi::DescriptorSetLayout* vtex_umbra_layouts[] = {
                inputs.layouts.camera_layout.get(), inputs.layouts.material_layout.get(),
                inputs.layouts.ibl_layout.get(),    inputs.umbra_receiver_layout,
                inputs.layouts.vtex_layout.get(),   inputs.layouts.empty_layout.get(),
                inputs.ambient_volume_layout};
            vtex_umbra_desc.set_layouts = vtex_umbra_layouts;
            if (!vtex_umbra_shaders.load(vtex_umbra_desc)) {
                WHALE_LOG_ERROR("app", "failed to load the virtual-textured UMBRA PBR shaders");
                return false;
            }
        }
        if (inputs.bindless_active) {
            // Bindless + VTEX: set 4 resolves the virtual product, set 5 stays the shared material
            // array. The UMBRA variant also swaps set 3 for the paged receiver.
            renderer::ShaderLibraryDesc bindless_vtex_desc = shader_desc;
            bindless_vtex_desc.fragment_directory = inputs.paths.shaders / "bindless_vtex";
            const rhi::DescriptorSetLayout* bindless_vtex_layouts[] = {
                inputs.layouts.camera_layout.get(), inputs.layouts.material_bindless_layout.get(),
                inputs.layouts.ibl_layout.get(),    inputs.layouts.shadow_receiver_layout.get(),
                inputs.layouts.vtex_layout.get(),   inputs.bindless_layout,
                inputs.ambient_volume_layout};
            bindless_vtex_desc.set_layouts = bindless_vtex_layouts;
            if (!bindless_vtex_shaders.load(bindless_vtex_desc)) {
                WHALE_LOG_ERROR("app", "failed to load bindless virtual-textured PBR shaders");
                return false;
            }
            if (inputs.umbra_active) {
                renderer::ShaderLibraryDesc bindless_vtex_umbra_desc = bindless_vtex_desc;
                bindless_vtex_umbra_desc.fragment_directory = inputs.paths.shaders / "bindless_vtex_umbra";
                const rhi::DescriptorSetLayout* bindless_vtex_umbra_layouts[] = {
                    inputs.layouts.camera_layout.get(), inputs.layouts.material_bindless_layout.get(),
                    inputs.layouts.ibl_layout.get(),    inputs.umbra_receiver_layout,
                    inputs.layouts.vtex_layout.get(),   inputs.bindless_layout,
                    inputs.ambient_volume_layout};
                bindless_vtex_umbra_desc.set_layouts = bindless_vtex_umbra_layouts;
                if (!bindless_vtex_umbra_shaders.load(bindless_vtex_umbra_desc)) {
                    WHALE_LOG_ERROR("app", "failed to load bindless virtual-textured UMBRA PBR shaders");
                    return false;
                }
            }
        }
    }

    return true;
}

} // namespace whale::pbr_sample
