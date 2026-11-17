#include "PbrRuntimeState.h"

namespace whale::pbr_sample {

void decode_runtime_state(bool umbra_active, bool color_chart_scene, const Options& options,
                          RuntimeState& state) {
    state.debug_view = options.umbra_debug && umbra_active ? 12u
                     : options.gi_probes          ? 10u
                     : options.lamina_debug       ? 14u
                     : options.debug_view != 0    ? options.debug_view
                     : options.ambient_volumes_debug ? 17u
                     : options.glint_diffuse_debug ? 16u
                     : options.glint_quality_debug ? 15u
                     : options.debug_shadow_cascades ? 7u
                     : options.debug_shadow_factor ? 8u
                     : options.debug_shadow_map    ? 9u
                                                   : 0u;
    state.ibl_enabled = !color_chart_scene;
    state.ibl_key_previous = false;
    state.shadows_enabled = options.shadows;
    state.shadow_key_previous = false;
    state.auto_exposure_key_previous = false;
    state.outline_enabled = options.outline;
    state.outline_key_previous = false;
    state.toon_ramp_enabled = options.toon_ramp;
    state.toon_ramp_key_previous = false;
    state.time_minus_previous = false;
    state.time_plus_previous = false;

    state.tonemap_operator = options.tonemap == "agx"
                                 ? renderer::color::TonemapOperator::Agx
                                 : options.tonemap == "neutral"
                                       ? renderer::color::TonemapOperator::Neutral
                                       : renderer::color::TonemapOperator::Aces;
    state.tonemap_params.exposure = options.tonemap_exposure;
    state.tonemap_params.curve = static_cast<u32>(state.tonemap_operator);
    state.tonemap_params.white_point = options.tonemap_white_point;
    state.tonemap_params.bloom_strength = options.bloom ? options.bloom_strength : 0.0f;
}

} // namespace whale::pbr_sample
