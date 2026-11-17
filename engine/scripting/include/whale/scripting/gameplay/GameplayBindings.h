#pragma once

// Unqualified names consumed by the generated C++ accessor bodies. The
// bindgen manifest names the real storage types ("Transform" and "Name"), so
// the generated code must see those names at global scope.
//
// This header is passed to whale_bindgen as `--include`:
//   --include whale/scripting/gameplay/GameplayBindings.h

#include "whale/scripting/gameplay/GameplayTypes.h"

using Transform = whale::Transform;
using Name = whale::NameComponent;
using SpinnerComponent = whale::gameplay::SpinnerComponent;
using EntityHandle = whale::gameplay::EntityHandle;
using PlayerIntent = whale::input::PlayerIntent;
