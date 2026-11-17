#include "whale/particles/ParticleSystem.h"

#include "whale/math/Math.h"

#include <algorithm>
#include <cmath>

namespace whale::particles {
namespace {

constexpr f32 kMinimumLifetime = 1.0e-4f;

[[nodiscard]] Vec3 safe_normalize(const Vec3& value, const Vec3& fallback) {
    if (length_squared(value) <= kEpsilon) {
        return fallback;
    }
    return normalize(value);
}

} // namespace

ParticleSystem::ParticleSystem(EmitterAsset asset, u64 seed) {
    set_asset(std::move(asset));
    set_seed(seed);
}

bool Particle::operator==(const Particle& other) const {
    return position.x == other.position.x && position.y == other.position.y &&
           position.z == other.position.z && velocity.x == other.velocity.x &&
           velocity.y == other.velocity.y && velocity.z == other.velocity.z &&
           age == other.age && lifetime == other.lifetime && rotation == other.rotation &&
           angular_velocity == other.angular_velocity && size_random == other.size_random &&
           serial == other.serial;
}

void ParticleSystem::set_asset(EmitterAsset asset) {
    asset_ = std::move(asset);
    // Hot reload is a re-resolve point: the new description may change looping,
    // duration or lifetime, so the cached playback type must be rebuilt.
    refresh_playback();
    max_particles_override_ = 0u;
    particles_.clear();
    // Avoid reserving a million slots for a malformed or authoring-only asset;
    // the vector still grows on demand up to max_particles.
    particles_.reserve(std::min<usize>(static_cast<usize>(asset_.max_particles), 65536u));
    burst_runtime_.assign(asset_.bursts.size(), ParticleBurstRuntime{});
    stats_ = ParticleSystemStats{};
    bounds_ = AABB{};
    bounds_valid_ = false;
    reset_emission();
}

void ParticleSystem::set_seed(u64 seed) {
    seed_ = seed;
    restart(true);
}

void ParticleSystem::refresh_playback() {
    playback_resolution_ = resolve_asset_playback_type(asset_);
    refresh_playback_resolution(asset_);
}

void ParticleSystem::set_playback_mode(PlaybackMode mode) {
    if (asset_.playback_mode == mode) {
        return;
    }
    asset_.playback_mode = mode;
    // Mode edit is a re-resolve point. Emission bytes and particle hashes are
    // not touched: only the cached resolution and the asset's in-memory mode.
    refresh_playback();
}

bool ParticleSystem::is_finished() const noexcept {
    // emitting_ flips to false only when a finite, non-looping clock expires;
    // compact_dead() then empties particles_. A looping or infinite emitter
    // never satisfies this.
    return !emitting_ && particles_.empty();
}

bool ParticleSystem::is_completed() const noexcept {
    return completion_enabled_ && is_finished() &&
           playback_resolution_.effective_type() == ResolvedPlaybackType::OneShot;
}

u64 ParticleSystem::effective_seed() const noexcept {
    return mix_particle_seed(seed_, asset_.random_seed);
}

void ParticleSystem::restart(bool keep_seed) {
    if (!keep_seed) {
        seed_ = mix_particle_seed(seed_, 0xA5A5A5A5u);
    }
    clear_particles();
    stats_ = ParticleSystemStats{};
    bounds_ = AABB{};
    bounds_valid_ = false;
    advance_accumulator_ = 0.0f;
    reset_emission();
}

void ParticleSystem::set_time_scale(f32 scale) noexcept {
    if (!std::isfinite(scale) || scale < 0.0f) {
        time_scale_ = 0.0f;
    } else {
        time_scale_ = scale;
    }
}

void ParticleSystem::step(f32 dt) {
    if (!playing_ || !(dt > 0.0f) || !std::isfinite(dt)) {
        return;
    }

    // Integrate the particles that already exist, then age them out. New
    // particles spawned below start at age zero.
    integrate(dt);
    compact_dead();
    if (emitting_) {
        emit_for_interval(dt);
    }
    rebuild_bounds();
    stats_.active = static_cast<u32>(particles_.size());
}

void ParticleSystem::advance(f32 delta) {
    if (!playing_ || !(delta > 0.0f) || !std::isfinite(delta) || time_scale_ <= 0.0f) {
        return;
    }
    advance_accumulator_ += delta * time_scale_;

    // Clamp the backlog before stepping, then keep whatever remains after the
    // cap instead of dropping the whole accumulator. The previous behavior made
    // advance(0.2) simulate fewer steps than two advance(0.1) calls.
    const f32 max_backlog = fixed_step_ * static_cast<f32>(kMaxParticleSubsteps);
    if (advance_accumulator_ > max_backlog) {
        advance_accumulator_ = max_backlog;
    }

    u32 steps = 0;
    while (advance_accumulator_ >= fixed_step_ && steps < kMaxParticleSubsteps) {
        step(fixed_step_);
        advance_accumulator_ -= fixed_step_;
        ++steps;
    }
}

void ParticleSystem::burst(u32 count) {
    ++stats_.manual_bursts;
    spawn_particles(count);
}

void ParticleSystem::clear_particles() {
    particles_.clear();
    next_serial_ = 0u;
}

void ParticleSystem::reset_emission() {
    emitter_time_ = 0.0f;
    start_delay_remaining_ = asset_.start_delay;
    emission_accumulator_ = 0.0f;
    emitting_ = true;
    burst_runtime_.assign(asset_.bursts.size(), ParticleBurstRuntime{});
    emission_rng_.seed(effective_seed(), 0u);
    stats_.emitter_time = 0.0f;
    stats_.burst_cycles_fired = 0u;
}

void ParticleSystem::emit_for_interval(f32 dt) {
    f32 remaining = dt;
    u32 guard = 0u;
    while (remaining > 1.0e-7f && emitting_ && guard < 1024u) {
        ++guard;
        if (start_delay_remaining_ > 0.0f) {
            const f32 skipped = std::min(remaining, start_delay_remaining_);
            start_delay_remaining_ -= skipped;
            remaining -= skipped;
            if (start_delay_remaining_ > 0.0f) {
                break;
            }
            continue;
        }

        if (asset_.duration > 0.0f && emitter_time_ >= asset_.duration - 1.0e-6f) {
            if (asset_.looping) {
                emitter_time_ = 0.0f;
                emission_accumulator_ = 0.0f;
                burst_runtime_.assign(asset_.bursts.size(), ParticleBurstRuntime{});
                continue;
            }
            emitting_ = false;
            break;
        }

        const f32 limit = asset_.duration > 0.0f ? asset_.duration - emitter_time_ : remaining;
        const f32 chunk = std::min(remaining, limit);
        const f32 previous_time = emitter_time_;
        emitter_time_ += chunk;
        remaining -= chunk;

        fire_due_bursts(previous_time);

        const f32 rate = std::max(0.0f, asset_.emission_rate.sample(emission_rng_.next_f32()));
        emission_accumulator_ += rate * chunk;
        const f32 whole = std::floor(emission_accumulator_);
        if (whole >= 1.0f) {
            const u32 spawn_count = static_cast<u32>(whole);
            emission_accumulator_ -= whole;
            spawn_particles(spawn_count);
        }

        if (asset_.duration > 0.0f && emitter_time_ >= asset_.duration - 1.0e-6f) {
            emitter_time_ = asset_.duration;
            if (asset_.looping) {
                emitter_time_ = 0.0f;
                emission_accumulator_ = 0.0f;
                burst_runtime_.assign(asset_.bursts.size(), ParticleBurstRuntime{});
            } else {
                emitting_ = false;
            }
        }
    }
    stats_.emitter_time = emitter_time_;
}

void ParticleSystem::fire_due_bursts(f32 previous_time) {
    for (usize index = 0; index < asset_.bursts.size(); ++index) {
        const ParticleBurst& burst = asset_.bursts[index];
        ParticleBurstRuntime& runtime = burst_runtime_[index];
        if (burst.cycles != 0u && runtime.fired_cycles >= burst.cycles) {
            continue;
        }

        f32 trigger = burst.time + burst.interval * static_cast<f32>(runtime.fired_cycles);
        u32 guard = 0u;
        while ((burst.cycles == 0u || runtime.fired_cycles < burst.cycles) &&
               trigger <= emitter_time_ + 1.0e-6f && guard < 4096u) {
            ++guard;
            if (trigger >= previous_time - 1.0e-6f) {
                const u32 count = emission_rng_.range_u32(burst.count_min, burst.count_max);
                spawn_particles(count);
                ++stats_.burst_cycles_fired;
            }
            ++runtime.fired_cycles;
            if (burst.interval <= 0.0f) {
                break;
            }
            trigger = burst.time + burst.interval * static_cast<f32>(runtime.fired_cycles);
        }
    }
}

void ParticleSystem::spawn_particles(u32 count) {
    if (count == 0u) {
        return;
    }
    const usize capacity = static_cast<usize>(capacity_particles());
    for (u32 index = 0; index < count; ++index) {
        if (particles_.size() >= capacity) {
            stats_.dropped += static_cast<u64>(count - index);
            break;
        }
        spawn_one();
        ++stats_.spawned;
    }
    stats_.active = static_cast<u32>(particles_.size());
}

void ParticleSystem::spawn_one() {
    const u32 serial = next_serial_++;
    Pcg32 rng(effective_seed(), static_cast<u64>(serial) * 2ull + 1ull);

    Particle particle;
    particle.serial = serial;
    particle.lifetime = std::max(kMinimumLifetime, asset_.lifetime.sample(rng.next_f32()));
    particle.size_random = rng.next_f32();
    particle.rotation = radians(asset_.rotation.sample(rng.next_f32()));
    particle.angular_velocity = radians(asset_.angular_velocity.sample(rng.next_f32()));
    const f32 speed = std::max(0.0f, asset_.initial_speed.sample(rng.next_f32()));

    Vec3 local_direction{0.0f, 1.0f, 0.0f};
    const Vec3 local_position = sample_shape_position(rng, local_direction);

    Vec3 direction = transform_.transform_direction(local_direction);
    direction = safe_normalize(direction, safe_normalize(asset_.direction, Vec3::unit_y()));
    if (asset_.spread_deg > 0.0f) {
        direction = rng.cone_direction(direction, radians(asset_.spread_deg));
    }
    direction = safe_normalize(direction, Vec3::unit_y());

    particle.position = transform_.transform_point(local_position);
    particle.velocity = direction * speed;
    particles_.push_back(particle);
}

Vec3 ParticleSystem::sample_shape_position(Pcg32& rng, Vec3& direction) const {
    const Vec3 axis = safe_normalize(asset_.direction, Vec3::unit_y());
    direction = axis;

    switch (asset_.shape) {
    case EmissionShape::Point:
        return Vec3::zero();

    case EmissionShape::Sphere: {
        const Vec3 point = rng.point_in_unit_sphere() * asset_.shape_radius;
        direction = safe_normalize(point, axis);
        return point;
    }

    case EmissionShape::Hemisphere: {
        const Vec3 point = rng.point_in_hemisphere(axis) * asset_.shape_radius;
        direction = safe_normalize(point, axis);
        return point;
    }

    case EmissionShape::Box:
        return rng.point_in_box(asset_.shape_extents);

    case EmissionShape::Cone:
        direction = rng.cone_direction(axis, radians(asset_.cone_angle_deg));
        return Vec3::zero();

    case EmissionShape::Circle:
        return rng.point_in_disc(axis, asset_.shape_radius);
    }
    return Vec3::zero();
}

void ParticleSystem::integrate(f32 dt) {
    const f32 damping = asset_.drag > 0.0f ? std::exp(-asset_.drag * dt) : 1.0f;
    for (Particle& particle : particles_) {
        particle.velocity *= damping;
        particle.velocity += asset_.gravity * dt;
        particle.position += particle.velocity * dt;
        particle.rotation += particle.angular_velocity * dt;
        particle.age += dt;
    }
}

void ParticleSystem::compact_dead() {
    usize write = 0;
    for (usize read = 0; read < particles_.size(); ++read) {
        Particle& particle = particles_[read];
        if (particle.age >= particle.lifetime) {
            ++stats_.killed;
            continue;
        }
        if (write != read) {
            particles_[write] = particle;
        }
        ++write;
    }
    particles_.resize(write);
}

void ParticleSystem::rebuild_bounds() {
    if (particles_.empty()) {
        bounds_ = AABB{};
        bounds_valid_ = false;
        return;
    }

    AABB bounds;
    for (const Particle& particle : particles_) {
        const f32 life = clamp(particle.age / particle.lifetime, 0.0f, 1.0f);
        const f32 size =
            std::max(0.0f, asset_.initial_size.eval(life, particle.size_random));
        const f32 extent = size * 0.75f;
        bounds.expand(particle.position + Vec3{extent, extent, extent});
        bounds.expand(particle.position - Vec3{extent, extent, extent});
    }
    bounds_ = bounds;
    bounds_valid_ = bounds.is_valid();
}

u32 ParticleSystem::capacity_particles() const noexcept {
    if (max_particles_override_ == 0u) {
        return asset_.max_particles;
    }
    return std::min(max_particles_override_, asset_.max_particles);
}

ParticleSystemStats ParticleSystem::stats() const noexcept {
    ParticleSystemStats result = stats_;
    result.active = static_cast<u32>(particles_.size());
    result.emitter_time = emitter_time_;
    return result;
}

} // namespace whale::particles
