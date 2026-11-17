#include "PbrGBuffer.h"

#include "PbrDescriptorLayouts.h"
#include "PbrOptions.h"
#include "PbrSampleUtils.h"
#include "PbrSceneTypes.h"
#include "whale/core/Log.h"
#include "whale/renderer/GBuffer.h"

namespace whale::pbr_sample {

GBufferPipelines::GBufferPipelines() = default;

bool GBufferPipelines::create(const GBufferCreateInputs& inputs) {
    if (!inputs.deferred_enabled) {
        return true;
    }
    const std::vector<u8> gbuffer_vertex_code =
        pbr_sample::read_binary_file(inputs.paths.shaders / "pbr.vert.spv");
    const std::vector<u8> gbuffer_skinned_vertex_code =
        pbr_sample::read_binary_file(inputs.paths.shaders / "pbr_skinned.vert.spv");
    const std::vector<u8> gbuffer_skin_cache_vertex_code =
        inputs.gpu_skin_active
            ? pbr_sample::read_binary_file(inputs.paths.shaders / "pbr_skincache_gbuffer.vert.spv")
            : std::vector<u8>{};
    const std::vector<u8> gbuffer_fragment_code =
        pbr_sample::read_binary_file(inputs.paths.shaders / "gbuffer.frag.spv");
    const std::vector<u8> gbuffer_alpha_fragment_code =
        pbr_sample::read_binary_file(inputs.paths.shaders / "gbuffer_alpha.frag.spv");
    const std::vector<u8> gbuffer_vtex_fragment_code =
        inputs.options.vtex ? pbr_sample::read_binary_file(inputs.paths.shaders / "gbuffer_vtex.frag.spv")
                            : std::vector<u8>{};
    const std::vector<u8> gbuffer_bindless_fragment_code =
        inputs.bindless_active
            ? pbr_sample::read_binary_file(inputs.paths.shaders / "gbuffer_bindless.frag.spv")
            : std::vector<u8>{};
    const std::vector<u8> gbuffer_bindless_vtex_fragment_code =
        (inputs.bindless_active && inputs.options.vtex)
            ? pbr_sample::read_binary_file(inputs.paths.shaders / "gbuffer_bindless_vtex.frag.spv")
            : std::vector<u8>{};
    if (gbuffer_vertex_code.empty() || gbuffer_skinned_vertex_code.empty() || gbuffer_fragment_code.empty() ||
        gbuffer_alpha_fragment_code.empty() ||
        (inputs.gpu_skin_active && gbuffer_skin_cache_vertex_code.empty()) ||
        (inputs.options.vtex && gbuffer_vtex_fragment_code.empty()) ||
        (inputs.bindless_active && gbuffer_bindless_fragment_code.empty()) ||
        (inputs.bindless_active && inputs.options.vtex && gbuffer_bindless_vtex_fragment_code.empty())) {
        WHALE_LOG_ERROR("app", "failed to read the GBuffer shaders");
        return false;
    }
    const auto formats = renderer::GBufferFormats::color_formats();
    std::vector<const rhi::DescriptorSetLayout*> gbuffer_layouts = {inputs.layouts.camera_layout.get(),
                                                                    inputs.layouts.material_layout.get()};
    std::vector<const rhi::DescriptorSetLayout*> gbuffer_vtex_layouts = {inputs.layouts.camera_layout.get(),
                                                                         inputs.layouts.material_layout.get(),
                                                                         inputs.layouts.vtex_layout.get()};
    // Both bindless GBuffer variants share set 2 (the VTEX layout when active), so the
    // array set bound at 3 survives a switch between textured and plain draws.
    std::vector<const rhi::DescriptorSetLayout*> gbuffer_bindless_layouts;
    if (inputs.bindless_active) {
        gbuffer_bindless_layouts = {
            inputs.layouts.camera_layout.get(), inputs.layouts.material_bindless_layout.get(),
            inputs.layouts.vtex_layout ? inputs.layouts.vtex_layout.get() : inputs.bindless_empty_layout,
            inputs.bindless_texture_layout};
    }
    const auto make_gbuffer_pipeline = [&](const std::vector<u8>& vertex, const std::vector<u8>& fragment,
                                           std::span<const rhi::VertexAttribute> vertex_attributes,
                                           std::vector<const rhi::DescriptorSetLayout*>& layouts,
                                           bool two_sided,
                                           std::span<const rhi::VertexAttribute> instance_attributes = {},
                                           u32 instance_stride = 0u) {
        rhi::PipelineDesc desc;
        desc.vertex_spirv = vertex;
        desc.fragment_spirv = fragment;
        desc.attributes = vertex_attributes;
        desc.descriptor_layouts = std::span<const rhi::DescriptorSetLayout*>(layouts.data(), layouts.size());
        desc.vertex_stride = sizeof(renderer::MeshVertex);
        desc.depth_test = true;
        desc.depth_write = true;
        desc.cull_back_faces = !two_sided;
        desc.use_swapchain_format = false;
        desc.color_format = formats[0];
        desc.color_format1 = formats[1];
        desc.color_format2 = formats[2];
        desc.color_format3 = formats[3];
        desc.color_attachment_count = renderer::GBufferFormats::kColorTargetCount;
        desc.depth_attachment = true;
        desc.front_face_clockwise = true;
        desc.instance_attributes = instance_attributes;
        desc.instance_stride = instance_stride;
        return inputs.device.create_pipeline(desc);
    };
    for (u32 skinned = 0; skinned < 2; ++skinned) {
        for (u32 double_sided = 0; double_sided < 2; ++double_sided) {
            opaque[skinned * 2 + double_sided] = make_gbuffer_pipeline(
                skinned != 0 ? gbuffer_skinned_vertex_code : gbuffer_vertex_code, gbuffer_fragment_code,
                skinned != 0 ? inputs.attributes : inputs.static_attributes, gbuffer_layouts,
                double_sided != 0);
            if (!opaque[skinned * 2 + double_sided]) {
                WHALE_LOG_ERROR("app", "failed to create a GBuffer pipeline (skinned={}, two-sided={})",
                                skinned != 0, double_sided != 0);
                return false;
            }
            if (inputs.options.vtex) {
                vtex[skinned * 2 + double_sided] = make_gbuffer_pipeline(
                    skinned != 0 ? gbuffer_skinned_vertex_code : gbuffer_vertex_code,
                    gbuffer_vtex_fragment_code, skinned != 0 ? inputs.attributes : inputs.static_attributes,
                    gbuffer_vtex_layouts, double_sided != 0);
                if (!vtex[skinned * 2 + double_sided]) {
                    WHALE_LOG_ERROR("app",
                                    "failed to create a virtual-textured GBuffer pipeline "
                                    "(skinned={}, two-sided={})",
                                    skinned != 0, double_sided != 0);
                    return false;
                }
            }
        }
    }
    // Alpha-test permutation: static attributes only, because the A/B fixture is a static
    // mesh. The material block and the texture bindings are the regular ones.
    for (u32 double_sided = 0; double_sided < 2; ++double_sided) {
        alpha[double_sided] =
            make_gbuffer_pipeline(gbuffer_vertex_code, gbuffer_alpha_fragment_code, inputs.static_attributes,
                                  gbuffer_layouts, double_sided != 0);
        if (!alpha[double_sided]) {
            WHALE_LOG_ERROR("app", "failed to create the alpha-test GBuffer pipeline (two-sided={})",
                            double_sided != 0);
            return false;
        }
        // Skinned cutout: the same fragment module with the skinned vertex stage, so a
        // skinned masked item keeps its palette blend instead of the bind pose.
        alpha_skinned[double_sided] =
            make_gbuffer_pipeline(gbuffer_skinned_vertex_code, gbuffer_alpha_fragment_code, inputs.attributes,
                                  gbuffer_layouts, double_sided != 0);
        if (!alpha_skinned[double_sided]) {
            WHALE_LOG_ERROR("app",
                            "failed to create the skinned alpha-test GBuffer pipeline "
                            "(two-sided={})",
                            double_sided != 0);
            return false;
        }
    }
    // `--scene-cull` deferred batch. Layout is the bindless GBuffer layout with the texture array
    // kept at set 3 (gbuffer.frag's BINDLESS slot) and the per-item material table appended at set
    // 8, which is where pbr_batch.vert reads the model matrix and the row. Created only when the
    // flag resolved, so an unused module never reaches the device.
    if (inputs.scene_cull_material_layout != nullptr) {
        const std::vector<u8> gbuffer_batch_vertex_code =
            pbr_sample::read_binary_file(inputs.paths.shaders / "pbr_batch.vert.spv");
        const std::vector<u8> gbuffer_batch_fragment_code =
            pbr_sample::read_binary_file(inputs.paths.shaders / "gbuffer_batch.frag.spv");
        if (gbuffer_batch_vertex_code.empty() || gbuffer_batch_fragment_code.empty()) {
            WHALE_LOG_WARN("scene-cull", "the deferred batch GBuffer modules are missing; the GBuffer keeps "
                                         "per-item draws");
        } else {
            std::vector<const rhi::DescriptorSetLayout*> gbuffer_batch_layouts = {
                inputs.layouts.camera_layout.get(),
                inputs.layouts.material_bindless_layout.get(),
                inputs.layouts.vtex_layout ? inputs.layouts.vtex_layout.get() : inputs.bindless_empty_layout,
                inputs.bindless_texture_layout,
                inputs.bindless_empty_layout,
                inputs.bindless_empty_layout,
                inputs.bindless_empty_layout,
                inputs.bindless_empty_layout,
                inputs.scene_cull_material_layout};
            batch_ready = true;
            for (u32 double_sided = 0; double_sided < 2; ++double_sided) {
                batch[double_sided] =
                    make_gbuffer_pipeline(gbuffer_batch_vertex_code, gbuffer_batch_fragment_code,
                                          inputs.static_attributes, gbuffer_batch_layouts, double_sided != 0,
                                          inputs.instance_attributes, static_cast<u32>(sizeof(Mat4)));
                if (!batch[double_sided]) {
                    WHALE_LOG_WARN("scene-cull",
                                   "failed to create the deferred batch GBuffer pipeline "
                                   "(two-sided={}); the GBuffer keeps per-item draws",
                                   double_sided != 0);
                    batch_ready = false;
                    break;
                }
            }
        }
    }
    // Strata page geometry into the deferred GBuffer. The pipeline desc is the flat GBuffer
    // desc with the vertex input removed and the culler's set 7 appended; the fragment module
    // and every attachment format stay identical, so the two paths write the same channels.
    const std::vector<u8> gbuffer_page_vertex_code =
        inputs.strata_page_ready
            ? pbr_sample::read_binary_file(inputs.paths.shaders / "strata_geometry.vert.spv")
            : std::vector<u8>{};
    const std::vector<u8> gbuffer_page_skinned_vertex_code =
        inputs.strata_page_skinned_ready
            ? pbr_sample::read_binary_file(inputs.paths.shaders / "strata_geometry_skinned.vert.spv")
            : std::vector<u8>{};
    const std::vector<u8> gbuffer_page_prev_palette_vertex_code =
        inputs.strata_page_prev_palette_ready
            ? pbr_sample::read_binary_file(inputs.paths.shaders / "strata_geometry_prev_palette.vert.spv")
            : std::vector<u8>{};
    if (inputs.strata_page_ready && inputs.strata_geometry_layout &&
        !gbuffer_page_vertex_code.empty()) {
        std::vector<const rhi::DescriptorSetLayout*> gbuffer_page_layouts = {
            inputs.layouts.camera_layout.get(), inputs.layouts.material_layout.get(),
            inputs.layouts.empty_layout.get(),  inputs.layouts.empty_layout.get(),
            inputs.layouts.empty_layout.get(),  inputs.layouts.empty_layout.get(),
            inputs.layouts.empty_layout.get(),  inputs.strata_geometry_layout};
        // Bindless page variant: set 3 is the shared texture array, set 7 the
        // geometry page pool. Everything else keeps the page layout.
        static std::vector<const rhi::DescriptorSetLayout*> gbuffer_page_bindless_layouts;
        if (inputs.bindless_active) {
            gbuffer_page_bindless_layouts = {
                inputs.layouts.camera_layout.get(), inputs.layouts.material_bindless_layout.get(),
                inputs.bindless_empty_layout,       inputs.bindless_texture_layout,
                inputs.layouts.empty_layout.get(),  inputs.layouts.empty_layout.get(),
                inputs.layouts.empty_layout.get(),  inputs.strata_geometry_layout};
        }
        page_bindless_ready = inputs.bindless_active && !gbuffer_bindless_fragment_code.empty();
        const auto make_page_gbuffer_pipeline =
            [&](const std::vector<u8>& vertex, const std::vector<u8>& fragment,
                const std::vector<const rhi::DescriptorSetLayout*>& layouts, bool two_sided) {
                rhi::PipelineDesc desc;
                desc.vertex_spirv = vertex;
                desc.fragment_spirv = fragment;
                desc.attributes = {};
                desc.descriptor_layouts = std::span<const rhi::DescriptorSetLayout*>(
                    const_cast<const rhi::DescriptorSetLayout**>(layouts.data()), layouts.size());
                desc.vertex_stride = 0;
                desc.depth_test = true;
                desc.depth_write = true;
                desc.cull_back_faces = !two_sided;
                desc.use_swapchain_format = false;
                desc.color_format = formats[0];
                desc.color_format1 = formats[1];
                desc.color_format2 = formats[2];
                desc.color_format3 = formats[3];
                desc.color_attachment_count = renderer::GBufferFormats::kColorTargetCount;
                desc.depth_attachment = true;
                desc.front_face_clockwise = true;
                desc.push_constant_size = 16;
                return inputs.device.create_pipeline(desc);
            };
        page_ready = true;
        for (u32 double_sided = 0; double_sided < 2; ++double_sided) {
            if (page_bindless_ready) {
                page_bindless[double_sided] =
                    make_page_gbuffer_pipeline(gbuffer_page_vertex_code, gbuffer_bindless_fragment_code,
                                               gbuffer_page_bindless_layouts, double_sided != 0);
                if (!page_bindless[double_sided]) {
                    WHALE_LOG_WARN("app",
                                   "failed to create the bindless Strata page GBuffer pipeline "
                                   "(two-sided={}); keeping the flat bindless path",
                                   double_sided != 0);
                    page_bindless_ready = false;
                }
            }
            page[double_sided] = make_page_gbuffer_pipeline(gbuffer_page_vertex_code, gbuffer_fragment_code,
                                                            gbuffer_page_layouts, double_sided != 0);
            if (!page[double_sided]) {
                WHALE_LOG_WARN("app",
                               "failed to create the Strata page GBuffer pipeline (two-sided={}); "
                               "using the flat GBuffer path",
                               double_sided != 0);
                page_ready = false;
            }
        }
        if (page_ready) {
            WHALE_LOG_INFO("strata", "geometry page GBuffer stage ready (deferred, set 7, quantized pool)");
        }
        if (inputs.strata_page_skinned_ready && !gbuffer_page_skinned_vertex_code.empty()) {
            page_skinned_ready = true;
            for (u32 double_sided = 0; double_sided < 2; ++double_sided) {
                page_skinned[double_sided] =
                    make_page_gbuffer_pipeline(gbuffer_page_skinned_vertex_code, gbuffer_fragment_code,
                                               gbuffer_page_layouts, double_sided != 0);
                if (!page_skinned[double_sided]) {
                    WHALE_LOG_WARN("app",
                                   "failed to create the skinned Strata page GBuffer pipeline "
                                   "(two-sided={}); skinned items keep the flat GBuffer path",
                                   double_sided != 0);
                    page_skinned_ready = false;
                }
            }
            if (page_skinned_ready) {
                WHALE_LOG_INFO("strata", "geometry page skinned GBuffer stage ready (deferred, set 1 "
                                         "palette, set 7 quantized pool)");
            }
        }
        if (inputs.strata_page_prev_palette_ready && !gbuffer_page_prev_palette_vertex_code.empty()) {
            page_prev_palette_ready = true;
            for (u32 double_sided = 0; double_sided < 2; ++double_sided) {
                page_prev_palette[double_sided] =
                    make_page_gbuffer_pipeline(gbuffer_page_prev_palette_vertex_code, gbuffer_fragment_code,
                                               gbuffer_page_layouts, double_sided != 0);
                if (!page_prev_palette[double_sided]) {
                    WHALE_LOG_WARN("app", "failed to create the previous-palette Strata page GBuffer "
                                          "pipeline; skinned items keep the current-palette page path");
                    page_prev_palette_ready = false;
                }
            }
            if (page_prev_palette_ready) {
                WHALE_LOG_INFO("strata", "previous-palette page GBuffer stage ready (deferred, set 1 "
                                         "binding 7, set 7 quantized pool)");
            }
        }
        // Alpha-test page permutation. It uses the unchanged flat gbuffer_alpha.frag.spv
        // (ALPHA_MASK=1) so the cutoff comparison, base-color alpha slot and velocity write
        // are the flat draw's; only the vertex source is the quantized page decode.
        if (!gbuffer_alpha_fragment_code.empty()) {
            page_alpha_ready = true;
            for (u32 double_sided = 0; double_sided < 2; ++double_sided) {
                page_alpha[double_sided] =
                    make_page_gbuffer_pipeline(gbuffer_page_vertex_code, gbuffer_alpha_fragment_code,
                                               gbuffer_page_layouts, double_sided != 0);
                if (!page_alpha[double_sided]) {
                    WHALE_LOG_WARN("app",
                                   "failed to create the alpha-test Strata page GBuffer pipeline "
                                   "(two-sided={}); alpha items keep the flat GBuffer path",
                                   double_sided != 0);
                    page_alpha_ready = false;
                }
            }
            if (page_alpha_ready) {
                WHALE_LOG_INFO("strata", "geometry page alpha GBuffer stage ready (deferred, ALPHA_MASK, "
                                         "set 7 quantized pool)");
            }
            // Skinned cutout page permutation. The cutout fragment module is shared with
            // the static alpha page pipeline; only the vertex stage changes, so the skin
            // blend and the alpha test compose exactly like the flat skinned cutout draw.
            if (inputs.strata_page_skinned_ready && !gbuffer_page_skinned_vertex_code.empty()) {
                page_skinned_alpha_ready = true;
                for (u32 double_sided = 0; double_sided < 2; ++double_sided) {
                    page_skinned_alpha[double_sided] = make_page_gbuffer_pipeline(
                        gbuffer_page_skinned_vertex_code, gbuffer_alpha_fragment_code, gbuffer_page_layouts,
                        double_sided != 0);
                    if (!page_skinned_alpha[double_sided]) {
                        WHALE_LOG_WARN("app",
                                       "failed to create the skinned alpha-test Strata page "
                                       "GBuffer pipeline (two-sided={}); skinned alpha items keep "
                                       "the flat GBuffer path",
                                       double_sided != 0);
                        page_skinned_alpha_ready = false;
                    }
                }
                if (page_skinned_alpha_ready) {
                    WHALE_LOG_INFO("strata", "geometry page skinned alpha GBuffer stage ready (deferred, "
                                             "ALPHA_MASK, set 1 palette, set 7 quantized pool)");
                }
            }
        }
        // VTEX page GBuffer permutation. gbuffer_vtex.frag already reads the runtime's
        // descriptor layout at set 2; only set 7 is appended in place of the empty sets.
        if (inputs.options.vtex && inputs.layouts.vtex_layout && !gbuffer_vtex_fragment_code.empty()) {
            std::vector<const rhi::DescriptorSetLayout*> gbuffer_page_vtex_layouts = {
                inputs.layouts.camera_layout.get(), inputs.layouts.material_layout.get(),
                inputs.layouts.vtex_layout.get(),   inputs.layouts.empty_layout.get(),
                inputs.layouts.empty_layout.get(),  inputs.layouts.empty_layout.get(),
                inputs.layouts.empty_layout.get(),  inputs.strata_geometry_layout};
            page_vtex_ready = true;
            for (u32 double_sided = 0; double_sided < 2; ++double_sided) {
                page_vtex[double_sided] =
                    make_page_gbuffer_pipeline(gbuffer_page_vertex_code, gbuffer_vtex_fragment_code,
                                               gbuffer_page_vtex_layouts, double_sided != 0);
                if (!page_vtex[double_sided]) {
                    WHALE_LOG_WARN("app",
                                   "failed to create the VTEX Strata page GBuffer pipeline "
                                   "(two-sided={}); VTEX items keep the flat GBuffer path",
                                   double_sided != 0);
                    page_vtex_ready = false;
                }
            }
            if (page_vtex_ready) {
                WHALE_LOG_INFO("strata", "geometry page VTEX GBuffer stage ready (deferred, set 2 VTEX, "
                                         "set 7 quantized pool)");
            }
            if (inputs.strata_page_skinned_ready && !gbuffer_page_skinned_vertex_code.empty()) {
                page_skinned_vtex_ready = true;
                for (u32 double_sided = 0; double_sided < 2; ++double_sided) {
                    page_skinned_vtex[double_sided] = make_page_gbuffer_pipeline(
                        gbuffer_page_skinned_vertex_code, gbuffer_vtex_fragment_code,
                        gbuffer_page_vtex_layouts, double_sided != 0);
                    if (!page_skinned_vtex[double_sided]) {
                        WHALE_LOG_WARN("app",
                                       "failed to create the skinned VTEX Strata page GBuffer "
                                       "pipeline (two-sided={}); skinned VTEX items keep the flat "
                                       "GBuffer path",
                                       double_sided != 0);
                        page_skinned_vtex_ready = false;
                    }
                }
                if (page_skinned_vtex_ready) {
                    WHALE_LOG_INFO("strata", "geometry page skinned VTEX GBuffer stage ready (deferred, "
                                             "set 1 palette, set 2 VTEX, set 7 pool)");
                }
            }
        }
    }
    if (inputs.bindless_active) {
        for (u32 skinned = 0; skinned < 2; ++skinned) {
            for (u32 double_sided = 0; double_sided < 2; ++double_sided) {
                bindless[skinned * 2 + double_sided] =
                    make_gbuffer_pipeline(skinned != 0 ? gbuffer_skinned_vertex_code : gbuffer_vertex_code,
                                          gbuffer_bindless_fragment_code,
                                          skinned != 0 ? inputs.attributes : inputs.static_attributes,
                                          gbuffer_bindless_layouts, double_sided != 0);
                if (!bindless[skinned * 2 + double_sided]) {
                    WHALE_LOG_ERROR("app",
                                    "failed to create a bindless GBuffer pipeline "
                                    "(skinned={}, two-sided={})",
                                    skinned != 0, double_sided != 0);
                    return false;
                }
                if (inputs.options.vtex) {
                    bindless_vtex[skinned * 2 + double_sided] = make_gbuffer_pipeline(
                        skinned != 0 ? gbuffer_skinned_vertex_code : gbuffer_vertex_code,
                        gbuffer_bindless_vtex_fragment_code,
                        skinned != 0 ? inputs.attributes : inputs.static_attributes, gbuffer_bindless_layouts,
                        double_sided != 0);
                    if (!bindless_vtex[skinned * 2 + double_sided]) {
                        WHALE_LOG_ERROR("app",
                                        "failed to create a bindless virtual-textured GBuffer "
                                        "pipeline (skinned={}, two-sided={})",
                                        skinned != 0, double_sided != 0);
                        return false;
                    }
                }
            }
        }
    }
    if (inputs.gpu_skin_active) {
        std::vector<const rhi::DescriptorSetLayout*> gbuffer_skin_cache_layouts = {
            inputs.layouts.camera_layout.get(), inputs.layouts.material_layout.get(),
            inputs.skin_cache_layout};
        for (u32 double_sided = 0; double_sided < 2; ++double_sided) {
            skin_cache[double_sided] = make_gbuffer_pipeline(gbuffer_skin_cache_vertex_code,
                                                             gbuffer_fragment_code, inputs.static_attributes,
                                                             gbuffer_skin_cache_layouts, double_sided != 0);
            if (!skin_cache[double_sided]) {
                WHALE_LOG_ERROR("app", "failed to create a GPU skin cache GBuffer pipeline (two-sided={})",
                                double_sided != 0);
                return false;
            }
        }
    }
    if (!lighting.create(inputs.device,
                         inputs.paths.shaders / (inputs.umbra_active ? "deferred_light_umbra.comp.spv"
                                                                     : "deferred_light.comp.spv"),
                         inputs.umbra_active)) {
        WHALE_LOG_ERROR("app", "failed to create the deferred lighting pass");
        return false;
    }

    return true;
}

} // namespace whale::pbr_sample
