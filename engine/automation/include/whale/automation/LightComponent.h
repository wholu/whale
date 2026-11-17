#pragma once

#include "whale/math/Vec.h"
#include "whale/scene/ComponentRegistry.h"

namespace whale::automation {

// Authored light data for the automation host. It is a normal scene component so
// snapshot undo, scene save/load, and the component tools all use one path. The
// renderer does not consume it in this slice; a future editor attachment maps it
// to renderer light parameters.
enum class LightKind : u8 {
    Directional = 0,
    Point = 1,
    Spot = 2,
};

struct LightComponent {
    u8 kind = static_cast<u8>(LightKind::Point);
    Vec3 color{1.0f, 1.0f, 1.0f};
    f32 intensity = 1.0f;
    f32 range = 10.0f;
    f32 inner_angle = 0.0f;
    f32 outer_angle = 45.0f;
    bool cast_shadows = false;
    bool enabled = true;
};

// Registers "LightComponent" with the scene serializer if it is not already
// present. Safe to call once per scene ComponentRegistry.
void register_light_component(ComponentRegistry& registry);

} // namespace whale::automation
