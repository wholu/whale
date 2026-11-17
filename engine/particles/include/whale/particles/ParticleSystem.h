#pragma once

#include <vector>

#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"
#include "whale/particles/EmitterAsset.h"
#include "whale/particles/ParticlePlaybackType.h"
#include "whale/particles/ParticleRng.h"

namespace whale::particles {

// Maximum fixed steps advanced by one advance() call. Prevents a long editor
// hitch from turning into an unbounded simulation spike; remaining time stays
// in the accumulator and is consumed by later frames.
inline constexpr u32 kMaxParticleSubsteps = 32;

struct Particle {
    Vec3 position{};
    Vec3 velocity{};
    f32 age = 0.0f;
    f32 lifetime = 1.0f;
    // Radians around the render axis (billboards) or world Y (meshes).
    f32 rotation = 0.0f;
    f32 angular_velocity = 0.0f;
    // Per-particle random sample in [0, 1], chosen at spawn and stable for the
    // particle's lifetime. Maps the authored min/max ranges.
    f32 size_random = 0.5f;
    u32 serial = 0;

    [[nodiscard]] bool operator==(const Particle& other) const;
};

struct ParticleSystemStats {
    u64 spawned = 0;
    u64 killed = 0;
    u64 dropped = 0;
    u64 manual_bursts = 0;
    u32 active = 0;
    f32 emitter_time = 0.0f;
    u32 burst_cycles_fired = 0;
};

struct ParticleBurstRuntime {
    u32 fired_cycles = 0;

    bool operator==(const ParticleBurstRuntime&) const = default;
};

// CPU particle emitter instance. Simulation is deterministic for a fixed seed:
// particles are stored in spawn order, each particle derives its random values
// from (seed, serial), and emission uses a fixed-step accumulator.
//
// The asset is copied at construction. Call set_asset() to hot-reload; that
// restarts the emitter while keeping the instance seed.
class ParticleSystem {
public:
    ParticleSystem() = default;
    explicit ParticleSystem(EmitterAsset asset, u64 seed = 1ull);

    void set_asset(EmitterAsset asset);
    [[nodiscard]] const EmitterAsset& asset() const noexcept { return asset_; }

    void set_seed(u64 seed);
    [[nodiscard]] u64 seed() const noexcept { return seed_; }
    [[nodiscard]] u64 effective_seed() const noexcept;

    // Clears particles and emission state. `keep_seed == false` derives a new
    // seed from the current seed, which is useful for non-deterministic quirks;
    // deterministic pipelines should keep the default.
    void restart(bool keep_seed = true);
    void set_playing(bool playing) noexcept { playing_ = playing; }
    [[nodiscard]] bool playing() const noexcept { return playing_; }
    void set_time_scale(f32 scale) noexcept;
    [[nodiscard]] f32 time_scale() const noexcept { return time_scale_; }

    void set_transform(const Mat4& world) noexcept { transform_ = world; }
    [[nodiscard]] const Mat4& transform() const noexcept { return transform_; }

    // One fixed simulation step. Does not apply time_scale; call advance() for
    // frame deltas. `dt <= 0` is ignored.
    void step(f32 dt);

    // Accumulates `delta * time_scale` and runs fixed steps of 1/60 s. The
    // remainder is retained so a sequence of advance() calls produces the same
    // total simulated time regardless of frame grouping. A backlog larger than
    // kMaxParticleSubsteps fixed steps is clamped, so one huge hitch cannot
    // spiral into an unbounded catch-up.
    void advance(f32 delta);

    // Fires `count` particles immediately (subject to max_particles). Manual
    // bursts do not advance the burst schedule and are counted separately.
    void burst(u32 count);

    [[nodiscard]] const std::vector<Particle>& particles() const noexcept { return particles_; }
    [[nodiscard]] std::vector<Particle>& particles() noexcept { return particles_; }
    [[nodiscard]] usize active_count() const noexcept { return particles_.size(); }
    // Authored capacity, or the per-instance override when one is set.
    [[nodiscard]] u32 capacity_particles() const noexcept;
    void set_max_particles_override(u32 limit) noexcept { max_particles_override_ = limit; }
    [[nodiscard]] u32 max_particles_override() const noexcept { return max_particles_override_; }
    [[nodiscard]] const AABB& bounds() const noexcept { return bounds_; }
    [[nodiscard]] bool bounds_valid() const noexcept { return bounds_valid_; }
    [[nodiscard]] ParticleSystemStats stats() const noexcept;

    [[nodiscard]] f32 emitter_time() const noexcept { return emitter_time_; }
    [[nodiscard]] const std::vector<ParticleBurstRuntime>& burst_runtime() const noexcept {
        return burst_runtime_;
    }

    // --- Opt-in playback type resolution / completion ----------------------
    // All of this is inert unless the caller asks for it: emission, particle
    // hashes and eviction order are untouched by the cached resolution.
    void set_playback_mode(PlaybackMode mode);
    [[nodiscard]] PlaybackMode playback_mode() const noexcept { return asset_.playback_mode; }
    [[nodiscard]] const PlaybackResolution& playback_resolution() const noexcept {
        return playback_resolution_;
    }
    // A OneShot whose clock stopped and whose particles all died.
    [[nodiscard]] bool is_finished() const noexcept;
    // "Completed" is only meaningful with the opt-in on and a proven OneShot.
    [[nodiscard]] bool is_completed() const noexcept;
    void set_playback_completion_enabled(bool enabled) noexcept { completion_enabled_ = enabled; }
    [[nodiscard]] bool playback_completion_enabled() const noexcept { return completion_enabled_; }

private:
    void refresh_playback();
    void clear_particles();
    void reset_emission();
    void spawn_particles(u32 count);
    void spawn_one();
    void emit_for_interval(f32 dt);
    void fire_due_bursts(f32 previous_time);
    void integrate(f32 dt);
    void compact_dead();
    void rebuild_bounds();
    [[nodiscard]] Vec3 sample_shape_position(Pcg32& rng, Vec3& direction) const;

    EmitterAsset asset_{};
    std::vector<Particle> particles_;
    std::vector<ParticleBurstRuntime> burst_runtime_;
    Mat4 transform_ = Mat4::identity();

    u64 seed_ = 1ull;
    u32 next_serial_ = 0u;
    u32 max_particles_override_ = 0u;
    f32 emitter_time_ = 0.0f;
    f32 start_delay_remaining_ = 0.0f;
    f32 emission_accumulator_ = 0.0f;
    f32 advance_accumulator_ = 0.0f;
    f32 time_scale_ = 1.0f;
    f32 fixed_step_ = 1.0f / 60.0f;
    bool playing_ = true;
    bool emitting_ = true;
    bool bounds_valid_ = false;

    Pcg32 emission_rng_{};
    AABB bounds_{};
    ParticleSystemStats stats_{};

    PlaybackResolution playback_resolution_{};
    bool completion_enabled_ = false;
};

} // namespace whale::particles
