#pragma once

#include "whale/game/ability/AbilityAttributes.h"
#include "whale/game/ability/AbilityTags.h"

#include <string>
#include <string_view>
#include <vector>

namespace whale::game::ability {

using EffectId = u32;
using EffectHandle = u64;

inline constexpr EffectId kInvalidEffect = 0;
inline constexpr EffectHandle kInvalidEffectHandle = 0;

enum class EffectDuration : u8 {
    // Applied to the base immediately; never stored as an active effect.
    Instant,
    // Stored until duration_ticks elapse.
    Duration,
    // Stored until explicitly removed.
    Infinite,
};

// A gameplay effect definition. `modifiers` are persistent while a Duration or
// Infinite effect is active (scaled by stack count). `periodic_modifiers` are
// applied to base values once on application (if execute_on_apply) and every
// period_ticks afterwards, like a damage-over-time effect.
struct EffectDefinition {
    std::string name;
    EffectDuration duration = EffectDuration::Instant;
    u32 duration_ticks = 0; // Duration only; 0 expires on the next tick
    u32 period_ticks = 0;   // 0 disables periodic execution
    bool execute_on_apply = true;
    u32 max_stacks = 1; // 1 refreshes instead of stacking
    bool refresh_duration_on_stack = true;
    bool reset_period_on_stack = true;
    TagContainer granted_tags;
    std::vector<AttributeModifier> modifiers;
    std::vector<AttributeModifier> periodic_modifiers;
};

// Read-only view of a live effect for UI/debugging and tests.
struct ActiveEffectInfo {
    EffectHandle handle = kInvalidEffectHandle;
    EffectId definition = kInvalidEffect;
    u32 stacks = 1;
    u32 remaining_ticks = 0;
    u32 ticks_until_period = 0;
};

} // namespace whale::game::ability
