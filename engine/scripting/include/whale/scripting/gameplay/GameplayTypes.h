#pragma once

// Gameplay binding surface for M17.3.
//
// The reflection dump registers the real scene storage (`whale::Transform` and
// `whale::NameComponent`) together with the sample component below. The generated
// C++ accessors therefore read and write the actual component payloads rather
// than a parallel copy. The aggregate header `GameplayBindings.h` provides the
// unqualified names the generated source expects.

#include "whale/input/PlayerIntent.h"
#include "whale/reflection/Reflect.h"
#include "whale/scene/Components.h"
#include "whale/scene/Entity.h"

#include <vector>

namespace whale::gameplay {

// The game's player-intent value is registered in the manifest under this
// name. Scripts receive it as a component mirror, so a behaviour can read the
// input GameWorld is about to consume and author the intent it wants instead.
using PlayerIntent = whale::input::PlayerIntent;

// A minimal custom component used by samples/script-game and the reload tests.
// speed is radians per second; enabled gates the managed update.
struct SpinnerComponent {
    f32 speed = 1.0f;
    bool enabled = true;

    WHALE_REFLECT(SpinnerComponent,
                WHALE_TYPE_FLAGS(whale::reflection::TypeFlags::Component |
                               whale::reflection::TypeFlags::Serializable),
                WHALE_FIELD(SpinnerComponent, speed), WHALE_FIELD(SpinnerComponent, enabled))
};

// Reflected entity handle wrapper. The generated C# mirror carries the
// unchanged 32-bit packed Entity handle so scripts can hold a checked handle
// without seeing a native index/generation split.
struct EntityHandle {
    Entity entity = kInvalidEntity;

    WHALE_REFLECT(EntityHandle, WHALE_TYPE_FLAGS(whale::reflection::TypeFlags::Component),
                WHALE_FIELD_AS(EntityHandle, entity, whale::reflection::FieldKind::Entity))
};

// Registers the gameplay binding surface. Idempotent; safe to call from the
// dump tool and from tests in the same process.
void register_gameplay_types();

// Canonical names in dump order. The dump uses this list so unrelated registry
// entries never leak into the generated manifest.
[[nodiscard]] std::vector<const reflection::TypeInfo*> gameplay_types();

} // namespace whale::gameplay
