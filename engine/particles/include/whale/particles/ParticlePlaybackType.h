#pragma once

#include <span>
#include <string>
#include <vector>

#include "whale/core/Config.h"

namespace whale::particles {

struct EmitterAsset;

// Authored intent. `Auto` asks the CPU resolver to infer the playback type;
// the other two values override the inference. Stored on EmitterAsset as an
// in-memory field only (see the note there) -- it is deliberately NOT part of
// the binary asset payload.
enum class PlaybackMode : u8 {
    Auto = 0,
    OneShot = 1,
    Continuous = 2,
};

// Resolved playback type produced by the CPU resolver.
enum class ResolvedPlaybackType : u8 {
    Undefined = 0,
    OneShot = 1,
    Continuous = 2,
};

// Why a resolver reached a conclusion. `None` is only used for a fresh,
// unresolved struct. The values are stable so tests and diagnostics can name
// them; they are never serialized.
enum class PlaybackReason : u8 {
    None = 0,

 // Authored mode won over the auto-detected result.
    ModeOverride,

 // Finite non-looping clock + a finite, positive particle lifetime. Whale
 // proves death by validation (lifetime.min > 0 and finite) plus the
 // runtime's compact_dead(), not by the reference's alive-attribute-writer analysis.
    FiniteLifetime,

 // Endless drivers.
    EmitterInfiniteLoop,  // looping == true, or duration <= 0 (infinite clock).
    EmitterOutlivesSystem, // a cycles == 0 burst repeats past a finite clock.
    ParticlesNeverDie,     // finite lifetime range with a non-positive bound.

 // Undecidable / degraded cases (all fall back to Continuous at runtime).
    ParticlesMayNeverDie, // lifetime driven by a curve; death is unprovable.
    CompleteIfUnused,     // finite bursts, no live particles: reference-style
 // "Complete If Unused" analogue, left Undefined.
    NoEnabledEmitters,    // system descriptor enabled no emitters.
    WaitingOnSystem,      // finite clock without a death proof (deferred).

 // Degenerate inputs -> Undefined, no endless loops.
    NonFiniteDuration,
    NonFiniteLifetime,
    EmptyBursts,
    InvalidRange,
    InvalidPriority,
};

[[nodiscard]] const char* playback_mode_name(PlaybackMode mode) noexcept;
[[nodiscard]] const char* resolved_playback_type_name(ResolvedPlaybackType type) noexcept;
[[nodiscard]] const char* playback_reason_name(PlaybackReason reason) noexcept;

// Reserved (out-of-band) render-budget priority. Whale has no system-level
// playback priority like the reference; the largest u32 is treated as an invalid input so
// the resolver can reject it instead of looping.
inline constexpr u32 kInvalidPlaybackPriority = ~0u;

// Optional system context: the emitters that are actually enabled for a
// system. When absent, the resolver inspects the single supplied asset.
struct PlaybackSystemDescriptor {
    std::vector<const EmitterAsset*> enabled_emitters;
    u32 priority = 0u;
};

// Per-emitter outcome. `secondary_reason` carries the auto-detected reason
// when an explicit mode overrides it.
struct EmitterPlaybackResult {
    usize emitter_index = 0u;
    ResolvedPlaybackType type = ResolvedPlaybackType::Undefined;
    PlaybackReason reason = PlaybackReason::None;
    PlaybackReason secondary_reason = PlaybackReason::None;
};

struct PlaybackResolution {
    ResolvedPlaybackType type = ResolvedPlaybackType::Undefined;
 // Used when `type` is Undefined: completion is conservative, so an
 // undecidable system is treated as Continuous and never retired.
    ResolvedPlaybackType fallback_type = ResolvedPlaybackType::Continuous;
    PlaybackMode mode = PlaybackMode::Auto;
    PlaybackReason reason = PlaybackReason::None;
    std::vector<EmitterPlaybackResult> emitters;
 // Non-fatal diagnostic text for Undefined/degenerate outcomes.
    std::string warning;
    bool valid = false;

    [[nodiscard]] ResolvedPlaybackType effective_type() const noexcept {
        return type == ResolvedPlaybackType::Undefined ? fallback_type : type;
    }
};

// Pure CPU resolver. `mode` overrides the auto-detection when it is not Auto.
// `system`, when supplied, supplies the enabled-emitter set and is used for
// the NoEnabledEmitters and multi-emitter aggregation rules.
[[nodiscard]] PlaybackResolution resolve_playback_type(
    const EmitterAsset& asset,
    PlaybackMode mode = PlaybackMode::Auto,
    const PlaybackSystemDescriptor* system = nullptr);

// Convenience: resolve using the asset's authored (in-memory) playback mode.
[[nodiscard]] PlaybackResolution resolve_asset_playback_type(
    const EmitterAsset& asset,
    const PlaybackSystemDescriptor* system = nullptr);

// Recompute the lightweight in-memory cache fields on an asset. Called by
// normalize_emitter_asset(), decode_emitter_asset(), and mode edits.
void refresh_playback_resolution(EmitterAsset& asset);

} // namespace whale::particles
