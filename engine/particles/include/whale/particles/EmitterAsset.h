#pragma once

#include "whale/core/Config.h"
#include "whale/core/FormatMagic.h"
#include "whale/math/Vec.h"
#include "whale/particles/ParticleCurve.h"
#include "whale/particles/ParticlePlaybackType.h"

#include <span>
#include <string>
#include <vector>

namespace whale::particles {

inline constexpr u32 kEmitterAssetMajor = 1;
// v1.1 adds authored `friction` (older payloads read back as 0).
inline constexpr u32 kEmitterAssetMinor = 1;
inline constexpr u32 kEmitterAssetMagic = format::magic_u32(format::kEmitter);
inline constexpr u32 kMaxCurveKeys = 4096;
inline constexpr u32 kMaxBursts = 256;
inline constexpr u32 kMaxEmitterParticles = 1000000;

enum class EmissionShape : u8 {
    Point = 0,
    Sphere = 1,
    Hemisphere = 2,
    Box = 3,
    Cone = 4,
    Circle = 5,
};

enum class ParticleRenderMode : u8 {
    Billboard = 0,
    Mesh = 1,
};

enum class ParticleSortMode : u8 {
    None = 0,
    BackToFront = 1,
    FrontToBack = 2,
    ByMaterial = 3,
};

[[nodiscard]] const char* emission_shape_name(EmissionShape shape) noexcept;
[[nodiscard]] const char* particle_render_mode_name(ParticleRenderMode mode) noexcept;
[[nodiscard]] const char* particle_sort_mode_name(ParticleSortMode mode) noexcept;

// A discrete emission event. `cycles == 0` repeats until the emitter stops;
// otherwise the burst fires exactly `cycles` times, spaced by `interval`
// seconds starting at `time`.
struct ParticleBurst {
    f32 time = 0.0f;
    u32 count_min = 1;
    u32 count_max = 1;
    u32 cycles = 1;
    f32 interval = 1.0f;

    bool operator==(const ParticleBurst&) const = default;
};

// Renderer-independent description of one CPU particle emitter. The asset is
// the source of truth for simulation and look; per-entity state (seed, play
// state) lives in ParticleEmitterComponent.
struct EmitterAsset {
    std::string name;

    // Emission. `duration <= 0` means the emitter runs forever. A looping
    // emitter restarts its emission clock (not existing particles) at
    // `duration`.
    f32 duration = 0.0f;
    bool looping = true;
    f32 start_delay = 0.0f;
    ScalarRange emission_rate{20.0f, 20.0f};
    std::vector<ParticleBurst> bursts;
    u32 max_particles = 1000;

    // Per-particle initial attributes.
    ScalarRange lifetime{1.0f, 1.0f};
    ScalarRange initial_speed{0.0f, 0.0f};
    ScalarRange initial_size{0.25f, 0.25f};
    // Degrees. Stored as radians in the runtime particle.
    ScalarRange rotation{0.0f, 0.0f};
    ScalarRange angular_velocity{0.0f, 0.0f};

    // Continuous forces.
    Vec3 gravity{0.0f, -9.81f, 0.0f};
    // Exponential damping coefficient (1/s). 0 disables drag.
    f32 drag = 0.0f;
    // v1.1: tangential velocity retained after a bounce (0 frictionless, 1
    // full stop). The renderer instance still owns the effective override; this
    // is the authored default a content tool can carry in the asset.
    f32 friction = 0.0f;

    // Shape. `direction` is the local emission axis; shapes that need a
    // surface normal derive it from the sampled position.
    EmissionShape shape = EmissionShape::Point;
    Vec3 direction{0.0f, 1.0f, 0.0f};
    Vec3 shape_extents{0.5f, 0.5f, 0.5f};
    f32 shape_radius = 0.5f;
    f32 cone_angle_deg = 25.0f;
    // Random cone around the sampled direction, in degrees.
    f32 spread_deg = 0.0f;

    // Look.
    ScalarCurve size_over_life{1.0f};
    ColorGradient color_over_life = ColorGradient::white();
    Vec4 tint{1.0f, 1.0f, 1.0f, 1.0f};
    ParticleRenderMode render_mode = ParticleRenderMode::Billboard;
    ParticleSortMode sort_mode = ParticleSortMode::BackToFront;
    u32 material = 0;
    // Mesh handle used when render_mode == Mesh.
    u32 mesh = 0;

    // Culling and budgeting. `cull_distance <= 0` disables the distance test.
    f32 cull_distance = 100.0f;
    u32 priority = 0;

    // Authoring seed. The runtime mixes it with the per-instance seed.
    u64 random_seed = 1;

    // --- Playback type (in-memory only) -----------------------------------
    // Authored playback mode. NOT written by encode_emitter_asset() and NOT
    // read by decode_emitter_asset(): the binary v1.1 format is unchanged.
    // decode() therefore resets this to Auto. Participates in operator==
    // because it is authored state, even though it is not serialized.
    PlaybackMode playback_mode = PlaybackMode::Auto;

    // Derived cache, refreshed by normalize_emitter_asset(),
    // decode_emitter_asset() and refresh_playback_resolution(). Never
    // serialized and deliberately excluded from operator== (two assets with
    // equal authored data compare equal regardless of cache freshness).
    ResolvedPlaybackType resolved_playback_type = ResolvedPlaybackType::Undefined;
    PlaybackReason playback_reason = PlaybackReason::None;
    std::string playback_warning;

    [[nodiscard]] bool operator==(const EmitterAsset& other) const;
};

// Sorts burst times and curve keys so hand-authored data validates. Does not
// change simulation semantics other than the documented duplicate-key rule.
void normalize_emitter_asset(EmitterAsset& asset);

// Returns false with a human-readable reason when the asset cannot be
// simulated or rendered safely. Curves must be normalized first.
[[nodiscard]] bool validate_emitter_asset(const EmitterAsset& asset, std::string* error = nullptr);

// Deterministic little-endian binary encoding:
//   header { u32 magic, u16 major, u16 minor, u32 payload_size }
//   payload fields in declaration order; counts are bounded before allocation.
[[nodiscard]] std::vector<u8> encode_emitter_asset(const EmitterAsset& asset);
[[nodiscard]] bool decode_emitter_asset(std::span<const u8> bytes, EmitterAsset& asset,
                                        std::string* error = nullptr);

} // namespace whale::particles
