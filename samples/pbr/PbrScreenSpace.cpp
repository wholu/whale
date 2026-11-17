#include "PbrScreenSpace.h"

#include "whale/core/Log.h"

namespace whale::pbr_sample {

void setup_screen_space_effects(rhi::Device& device, const std::filesystem::path& shader_directory,
                                const Options& options, ScreenSpaceSetup& state) {
    state.ssao_settings.radius = options.ssao_radius;
    state.ssao_settings.intensity = options.ssao_intensity;
    state.ssr_settings.steps = options.ssr_steps;
    state.ssr_settings.material_roughness = 0.22f;
    // Hi-Z is selected at runtime: without a bound pyramid the trace runs the linear march.
    state.ssr_settings.hiz_enabled = options.ssr_hiz;
    state.ssr_settings.hiz_start_level = options.ssr_hiz_start_level;
    state.ssr_settings.hiz_max_cells = options.ssr_hiz_max_cells;
    state.ssr_settings.cone_enabled = options.ssr_cone;
    state.ssr_settings.temporal.enabled = !options.ssr_no_temporal;
    state.screen_space_settings.ao_strength = 0.70f;
    state.screen_space_settings.reflection_strength = 0.55f;
    state.screen_space_settings.material_roughness = state.ssr_settings.material_roughness;

    if (options.ssao && !state.ssao_pass.create(device, shader_directory / "ssao.comp.spv",
                                                shader_directory / "ssao_blur.comp.spv")) {
        WHALE_LOG_WARN("app", "SSAO is unavailable on this device; continuing without it");
    }
    if (options.ssr && !state.ssr_pass.create(device, shader_directory / "ssr_trace.comp.spv",
                                              shader_directory / "ssr_resolve.frag.spv",
                                              shader_directory / "fullscreen.vert.spv",
                                              shader_directory / "ssr_temporal.comp.spv")) {
        WHALE_LOG_WARN("app", "SSR is unavailable on this device; continuing without it");
    }
    if ((options.ssao || options.ssr) &&
        !state.screen_space_composite.create(device, shader_directory / "fullscreen.vert.spv",
                                             shader_directory / "screen_space_composite.frag.spv")) {
        WHALE_LOG_WARN("app", "screen-space composite is unavailable; SSAO/SSR are skipped");
    }
}

ScreenSpaceFrameResult record_screen_space(ScreenSpaceSetup& setup, const ScreenSpaceFrameInputs& inputs) {
    ScreenSpaceFrameResult result;
    result.source = inputs.hdr;

    // SSAO reads depth, and the GBuffer normal/material targets on the deferred path. The forward
    // path passes kInvalid for both and the pass falls back to depth reconstruction.
    renderer::TextureHandle ao_handle = renderer::FrameGraph::kInvalid;
    if (inputs.options.ssao && setup.ssao_pass.valid()) {
        renderer::SsaoInputs ssao_inputs;
        ssao_inputs.depth = inputs.depth;
        ssao_inputs.normals = inputs.gbuffer_normals;
        ao_handle = setup.ssao_pass.add_to_graph(inputs.graph, ssao_inputs, inputs.view, setup.ssao_settings);
        if (ao_handle == renderer::FrameGraph::kInvalid) {
            WHALE_LOG_WARN("app", "SSAO graph chain could not be built");
        }
    }
    result.ao = ao_handle;

    // Glint's L2 reflections own the reflection buffer when they are on; SSR must not add a
    // second trace over the same pixels.
    renderer::TextureHandle reflection_handle = renderer::FrameGraph::kInvalid;
    if (inputs.options.ssr && setup.ssr_pass.valid() && !inputs.glint_reflections) {
        renderer::SsrInputs ssr_inputs;
        ssr_inputs.depth = inputs.depth;
        ssr_inputs.normals = inputs.gbuffer_normals;
        ssr_inputs.material = inputs.gbuffer_material;
        ssr_inputs.scene_color = inputs.hdr;
        ssr_inputs.velocity = inputs.velocity;
        ssr_inputs.fallback_ibl = inputs.fallback_ibl;
        ssr_inputs.fallback_max_lod = inputs.fallback_max_lod;
        ssr_inputs.normals_encoded = false;
        ssr_inputs.hzb = inputs.hzb;
        if (ssr_inputs.hzb.valid()) {
            result.readback_hzb_layout = ssr_inputs.hzb.layout;
        }
        reflection_handle =
            setup.ssr_pass.add_to_graph(inputs.graph, ssr_inputs, inputs.view, setup.ssr_settings);
        // Persist the handles the optional readback mode needs. This records only graph handles; it
        // does not add a pass or alter the rendered frame.
        result.readback_depth = ssr_inputs.depth;
        result.readback_normals = ssr_inputs.normals;
        result.readback_material = ssr_inputs.material;
        result.readback_velocity = ssr_inputs.velocity;
        result.readback_scene = ssr_inputs.scene_color;
        if (reflection_handle == renderer::FrameGraph::kInvalid) {
            WHALE_LOG_WARN("app", "SSR graph chain could not be built");
        } else if (ssr_inputs.hzb.valid()) {
            // The pyramid is an external buffer, so the graph cannot infer the edge. Order the
            // trace pass after the build; execution order otherwise follows registration.
            inputs.graph.add_pass_dependency("ssr.trace", "strata.hzb.build");
        }
    }
    result.reflection = reflection_handle;

    if (ao_handle != renderer::FrameGraph::kInvalid || reflection_handle != renderer::FrameGraph::kInvalid) {
        renderer::ScreenSpaceCompositeInputs composite_inputs;
        composite_inputs.scene_color = inputs.hdr;
        composite_inputs.depth = inputs.depth;
        composite_inputs.ao = ao_handle;
        composite_inputs.reflection = reflection_handle;
        composite_inputs.normals = inputs.gbuffer_normals;
        composite_inputs.material = inputs.gbuffer_material;
        const renderer::TextureHandle composite = setup.screen_space_composite.add_to_graph(
            inputs.graph, composite_inputs, inputs.view, setup.screen_space_settings);
        if (composite != renderer::FrameGraph::kInvalid) {
            result.source = composite;
        }
    }
    return result;
}

} // namespace whale::pbr_sample
