#pragma once

// Per-frame player intent sampled from the input layer.
//
// This is the one intent value shared by the game simulation, the headless
// runner, and gameplay scripts. Moving it into whale_input keeps the reflected
// type (exposed to C# as `PlayerIntent`) identical to the value GameWorld
// consumes; there is no parallel mirror struct that could drift.

#include "whale/math/Vec.h"
#include "whale/reflection/Reflect.h"

namespace whale::input {

struct PlayerIntent {
    Vec2 move{};   // x = strafe right, y = forward
    bool sprint = false;
    bool jump = false;
    bool pause = false;

    WHALE_REFLECT(PlayerIntent,
                WHALE_TYPE_FLAGS(whale::reflection::TypeFlags::Struct |
                               whale::reflection::TypeFlags::Component |
                               whale::reflection::TypeFlags::Serializable),
                WHALE_FIELD(PlayerIntent, move), WHALE_FIELD(PlayerIntent, sprint),
                WHALE_FIELD(PlayerIntent, jump), WHALE_FIELD(PlayerIntent, pause))
};

} // namespace whale::input
