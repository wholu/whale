// (playback
// type resolver) were read for concepts only. This file is in Whale
// style; no the reference code is copied.
//
// Mapping note (honest): the reference proves death with an alive-attribute writer
// analysis. Whale has no attribute graph -- every spawned particle gets a
// finite positive lifetime that spawn_one() clamps to kMinimumLifetime, and
// compact_dead() removes it. We therefore treat "validated finite positive
// lifetime range" as the death proof. A curve-driven lifetime is NOT a proof
// (samples are not bounded by validation), so it degrades to Undefined.

#include "whale/particles/ParticlePlaybackType.h"

#include "whale/particles/EmitterAsset.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace whale::particles {

const char* playback_mode_name(PlaybackMode mode) noexcept {
    switch (mode) {
    case PlaybackMode::Auto:
        return "Auto";
    case PlaybackMode::OneShot:
        return "OneShot";
    case PlaybackMode::Continuous:
        return "Continuous";
    }
    return "Unknown";
}

const char* resolved_playback_type_name(ResolvedPlaybackType type) noexcept {
    switch (type) {
    case ResolvedPlaybackType::Undefined:
        return "Undefined";
    case ResolvedPlaybackType::OneShot:
        return "OneShot";
    case ResolvedPlaybackType::Continuous:
        return "Continuous";
    }
    return "Unknown";
}

const char* playback_reason_name(PlaybackReason reason) noexcept {
    switch (reason) {
    case PlaybackReason::None:
        return "None";
    case PlaybackReason::ModeOverride:
        return "ModeOverride";
    case PlaybackReason::FiniteLifetime:
        return "FiniteLifetime";
    case PlaybackReason::EmitterInfiniteLoop:
        return "EmitterInfiniteLoop";
    case PlaybackReason::EmitterOutlivesSystem:
        return "EmitterOutlivesSystem";
    case PlaybackReason::ParticlesNeverDie:
        return "ParticlesNeverDie";
    case PlaybackReason::ParticlesMayNeverDie:
        return "ParticlesMayNeverDie";
    case PlaybackReason::CompleteIfUnused:
        return "CompleteIfUnused";
    case PlaybackReason::NoEnabledEmitters:
        return "NoEnabledEmitters";
    case PlaybackReason::WaitingOnSystem:
        return "WaitingOnSystem";
    case PlaybackReason::NonFiniteDuration:
        return "NonFiniteDuration";
    case PlaybackReason::NonFiniteLifetime:
        return "NonFiniteLifetime";
    case PlaybackReason::EmptyBursts:
        return "EmptyBursts";
    case PlaybackReason::InvalidRange:
        return "InvalidRange";
    case PlaybackReason::InvalidPriority:
        return "InvalidPriority";
    }
    return "Unknown";
}

namespace {

struct Finding {
    ResolvedPlaybackType type = ResolvedPlaybackType::Undefined;
    PlaybackReason reason = PlaybackReason::None;
    PlaybackReason secondary = PlaybackReason::None;
};

[[nodiscard]] std::string warning_for(PlaybackReason reason, ResolvedPlaybackType type) {
    if (type != ResolvedPlaybackType::Undefined) {
        return {};
    }
    return std::string("playback type undecidable (") + playback_reason_name(reason) +
           "); treating as Continuous for completion";
}

// Resolves one emitter with no coupling to a system. The checks are ordered so
// degenerate inputs are rejected before any endless-loop rule can fire.
[[nodiscard]] Finding resolve_one(const EmitterAsset& asset) {
    if (!std::isfinite(asset.duration)) {
        return {ResolvedPlaybackType::Undefined, PlaybackReason::NonFiniteDuration};
    }
    if (!std::isfinite(asset.lifetime.min) || !std::isfinite(asset.lifetime.max)) {
        return {ResolvedPlaybackType::Undefined, PlaybackReason::NonFiniteLifetime};
    }
    if (!std::isfinite(asset.emission_rate.min) || !std::isfinite(asset.emission_rate.max)) {
        return {ResolvedPlaybackType::Undefined, PlaybackReason::InvalidRange};
    }
    if (asset.priority == kInvalidPlaybackPriority) {
        return {ResolvedPlaybackType::Undefined, PlaybackReason::InvalidPriority};
    }
    if (asset.lifetime.max < asset.lifetime.min || asset.emission_rate.max < asset.emission_rate.min) {
        return {ResolvedPlaybackType::Undefined, PlaybackReason::InvalidRange};
    }
    for (const ParticleBurst& burst : asset.bursts) {
        if (!std::isfinite(burst.time) || !std::isfinite(burst.interval) || burst.time < 0.0f ||
            burst.interval < 0.0f || burst.count_max == 0u ||
            (burst.cycles != 1u && burst.interval <= 0.0f)) {
            return {ResolvedPlaybackType::Undefined, PlaybackReason::EmptyBursts};
        }
    }

 // Endless drivers dominate everything else.
    if (asset.looping || asset.duration <= 0.0f) {
        return {ResolvedPlaybackType::Continuous, PlaybackReason::EmitterInfiniteLoop};
    }
 // A cycles == 0 burst repeats until the emitter stops, so it outlives a
 // finite emission clock.
    for (const ParticleBurst& burst : asset.bursts) {
        if (burst.cycles == 0u) {
            return {ResolvedPlaybackType::Continuous, PlaybackReason::EmitterOutlivesSystem};
        }
    }

 // Death proof. Whale validation guarantees lifetime.min > 0 for a valid
 // asset; a curve-driven range cannot be proven bounded without sampling.
    if (asset.lifetime.min <= 0.0f) {
        return {ResolvedPlaybackType::Continuous, PlaybackReason::ParticlesNeverDie};
    }
    if (asset.lifetime.curve_enabled) {
        return {ResolvedPlaybackType::Undefined, PlaybackReason::WaitingOnSystem,
                PlaybackReason::ParticlesMayNeverDie};
    }

 // Finite clock + finite particle lifetimes. Without a continuous emission
 // rate the emitter only fires a fixed burst set and leaves no live
 // particles; that is Whale's CompleteIfUnused analogue and stays Undefined
 // because the resolver cannot prove nobody consumes the instance.
    if (!(asset.emission_rate.max > 0.0f)) {
        return {ResolvedPlaybackType::Undefined, PlaybackReason::CompleteIfUnused};
    }
    return {ResolvedPlaybackType::OneShot, PlaybackReason::FiniteLifetime};
}

[[nodiscard]] ResolvedPlaybackType aggregate_type(const std::vector<Finding>& findings,
                                                  PlaybackReason& reason) {
    bool any_continuous = false;
    bool any_undefined = false;
    for (const Finding& finding : findings) {
        if (finding.type == ResolvedPlaybackType::Continuous) {
            any_continuous = true;
        } else if (finding.type == ResolvedPlaybackType::Undefined) {
            any_undefined = true;
        }
    }
    if (any_continuous) {
        reason = PlaybackReason::EmitterInfiniteLoop;
        for (const Finding& finding : findings) {
            if (finding.type == ResolvedPlaybackType::Continuous) {
                reason = finding.reason;
                break;
            }
        }
        return ResolvedPlaybackType::Continuous;
    }
    if (any_undefined) {
        for (const Finding& finding : findings) {
            if (finding.type == ResolvedPlaybackType::Undefined) {
                reason = finding.reason;
                break;
            }
        }
        return ResolvedPlaybackType::Undefined;
    }
    reason = PlaybackReason::FiniteLifetime;
    return ResolvedPlaybackType::OneShot;
}

} // namespace

PlaybackResolution resolve_playback_type(const EmitterAsset& asset, PlaybackMode mode,
                                          const PlaybackSystemDescriptor* system) {
    PlaybackResolution result;
    result.mode = mode;

    std::vector<Finding> findings;
    if (system == nullptr) {
        findings.push_back(resolve_one(asset));
    } else {
        if (system->priority == kInvalidPlaybackPriority) {
            findings.push_back({ResolvedPlaybackType::Undefined, PlaybackReason::InvalidPriority});
        } else if (system->enabled_emitters.empty()) {
            findings.push_back({ResolvedPlaybackType::Undefined, PlaybackReason::NoEnabledEmitters});
        } else {
            for (const EmitterAsset* enabled : system->enabled_emitters) {
                findings.push_back(enabled != nullptr ? resolve_one(*enabled)
                                                      : Finding{ResolvedPlaybackType::Undefined,
                                                                PlaybackReason::EmptyBursts});
            }
        }
    }

    PlaybackReason aggregate_reason = PlaybackReason::None;
    result.type = aggregate_type(findings, aggregate_reason);
    result.reason = aggregate_reason;
    result.emitters.reserve(findings.size());
    for (usize index = 0; index < findings.size(); ++index) {
        const Finding& finding = findings[index];
        result.emitters.push_back(
            EmitterPlaybackResult{index, finding.type, finding.reason, finding.secondary});
    }

    if (mode != PlaybackMode::Auto) {
        const ResolvedPlaybackType forced = mode == PlaybackMode::OneShot
                                                ? ResolvedPlaybackType::OneShot
                                                : ResolvedPlaybackType::Continuous;
        for (EmitterPlaybackResult& emitter : result.emitters) {
            if (emitter.type != forced) {
                emitter.secondary_reason = emitter.reason;
                emitter.type = forced;
                emitter.reason = PlaybackReason::ModeOverride;
            }
        }
        result.type = forced;
        result.reason = PlaybackReason::ModeOverride;
    }

    result.warning = warning_for(result.reason, result.type);
    result.valid = result.type != ResolvedPlaybackType::Undefined;
    return result;
}

PlaybackResolution resolve_asset_playback_type(const EmitterAsset& asset,
                                                const PlaybackSystemDescriptor* system) {
    return resolve_playback_type(asset, asset.playback_mode, system);
}

void refresh_playback_resolution(EmitterAsset& asset) {
    const PlaybackResolution resolution = resolve_asset_playback_type(asset);
    asset.resolved_playback_type = resolution.type;
    asset.playback_reason = resolution.reason;
    asset.playback_warning = resolution.warning;
}

} // namespace whale::particles
