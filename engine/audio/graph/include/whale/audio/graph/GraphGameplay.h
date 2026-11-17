#pragma once

#include "whale/audio/graph/GraphTypes.h"

#include <string>
#include <string_view>
#include <vector>

namespace whale::sgraph {

class GraphRuntime;
struct GraphVoiceHandle;

// Gameplay values a graph can bind to. Surface is the normalized material
// index used by the footstep demo (0 concrete .. 3 grass/metal depending on
// the caller's authored table), weapon is the weapon class index, speed is
// metres per second, and distance/azimuth/occlusion come from the spatial
// layer.
struct GraphGameplayState {
    f32 speed = 0.0f;
    f32 surface = 0.0f;
    f32 weapon = 0.0f;
    f32 intensity = 1.0f;
    f32 distance = 1.0f;
    f32 azimuth_degrees = 0.0f;
    f32 occlusion = 0.0f;
};

enum class GraphGameplayField : u8 {
    Speed = 0,
    Surface,
    Weapon,
    Intensity,
    Distance,
    Azimuth,
    Occlusion,
};

struct GraphGameplayBinding {
    std::string parameter;
    GraphGameplayField field = GraphGameplayField::Intensity;
    f32 input_min = 0.0f;
    f32 input_max = 1.0f;
    f32 output_min = 0.0f;
    f32 output_max = 1.0f;

    [[nodiscard]] f32 map(f32 value) const noexcept;
};

// Authored mapping from gameplay fields to graph parameters. Applying the set
// writes atomic targets; it never blocks the audio thread.
class GraphGameplayBindingSet {
public:
    [[nodiscard]] bool add(GraphGameplayBinding binding);
    [[nodiscard]] const std::vector<GraphGameplayBinding>& bindings() const noexcept { return bindings_; }
    void apply(GraphRuntime& runtime, GraphVoiceHandle voice, const GraphGameplayState& state) const;

    [[nodiscard]] static f32 field_value(const GraphGameplayState& state,
                                         GraphGameplayField field) noexcept;
    [[nodiscard]] static const char* field_name(GraphGameplayField field) noexcept;

private:
    std::vector<GraphGameplayBinding> bindings_;
};

} // namespace whale::sgraph
