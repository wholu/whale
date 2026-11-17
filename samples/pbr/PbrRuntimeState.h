#pragma once

// The sample's per-frame runtime state decode: the debug-view cascade, the
// runtime toggle/key-edge latches, and the initial tonemap parameters.
//
// Moved verbatim out of samples/pbr/main.cpp by the module-layout split lane;
// the behavior is unchanged.

#include "whale/renderer/ColorGrading.h"
#include "whale/renderer/Tonemap.h"

#include "PbrOptions.h"

namespace whale::pbr_sample {

struct RuntimeState {
    whale::u32 debug_view = 0;
    bool ibl_enabled = false;
    bool ibl_key_previous = false;
    bool shadows_enabled = false;
    bool shadow_key_previous = false;
    bool auto_exposure_key_previous = false;
    bool outline_enabled = false;
    bool outline_key_previous = false;
    bool toon_ramp_enabled = false;
    bool toon_ramp_key_previous = false;
    bool time_minus_previous = false;
    bool time_plus_previous = false;
    renderer::TonemapParams tonemap_params{};
    renderer::color::TonemapOperator tonemap_operator = renderer::color::TonemapOperator::Aces;
};

// Resolves the debug view, the toggles and the initial tonemap parameters from
// the options and the scene flags. Pure decode: no device or scene state.
void decode_runtime_state(bool umbra_active, bool color_chart_scene, const Options& options,
                          RuntimeState& state);

} // namespace whale::pbr_sample
