#include "whale/audio/graph/GraphGameplay.h"

#include "whale/audio/graph/GraphRuntime.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace whale::sgraph {

f32 GraphGameplayBinding::map(f32 value) const noexcept {
    const f32 safe_input_min = std::isfinite(input_min) ? input_min : 0.0f;
    const f32 safe_input_max = std::isfinite(input_max) ? input_max : 1.0f;
    const f32 safe_output_min = std::isfinite(output_min) ? output_min : 0.0f;
    const f32 safe_output_max = std::isfinite(output_max) ? output_max : safe_output_min;
    f32 normalized = 0.0f;
    if (std::isfinite(value)) {
        if (safe_input_max > safe_input_min) {
            normalized = std::clamp((value - safe_input_min) / (safe_input_max - safe_input_min),
                                    0.0f, 1.0f);
        } else {
            normalized = value >= safe_input_max ? 1.0f : 0.0f;
        }
    }
    return safe_output_min + (safe_output_max - safe_output_min) * normalized;
}

bool GraphGameplayBindingSet::add(GraphGameplayBinding binding) {
    if (binding.parameter.empty()) {
        return false;
    }
    if (!std::isfinite(binding.input_min) || !std::isfinite(binding.input_max) ||
        !std::isfinite(binding.output_min) || !std::isfinite(binding.output_max)) {
        return false;
    }
    bindings_.push_back(std::move(binding));
    return true;
}

void GraphGameplayBindingSet::apply(GraphRuntime& runtime, GraphVoiceHandle voice,
                                    const GraphGameplayState& state) const {
    for (const GraphGameplayBinding& binding : bindings_) {
        (void)runtime.set_parameter(voice, binding.parameter,
                                    binding.map(field_value(state, binding.field)));
    }
}

f32 GraphGameplayBindingSet::field_value(const GraphGameplayState& state,
                                         GraphGameplayField field) noexcept {
    switch (field) {
    case GraphGameplayField::Speed:
        return state.speed;
    case GraphGameplayField::Surface:
        return state.surface;
    case GraphGameplayField::Weapon:
        return state.weapon;
    case GraphGameplayField::Intensity:
        return state.intensity;
    case GraphGameplayField::Distance:
        return state.distance;
    case GraphGameplayField::Azimuth:
        return state.azimuth_degrees;
    case GraphGameplayField::Occlusion:
        return state.occlusion;
    }
    return 0.0f;
}

const char* GraphGameplayBindingSet::field_name(GraphGameplayField field) noexcept {
    switch (field) {
    case GraphGameplayField::Speed:
        return "speed";
    case GraphGameplayField::Surface:
        return "surface";
    case GraphGameplayField::Weapon:
        return "weapon";
    case GraphGameplayField::Intensity:
        return "intensity";
    case GraphGameplayField::Distance:
        return "distance";
    case GraphGameplayField::Azimuth:
        return "azimuth";
    case GraphGameplayField::Occlusion:
        return "occlusion";
    }
    return "unknown";
}

} // namespace whale::sgraph
