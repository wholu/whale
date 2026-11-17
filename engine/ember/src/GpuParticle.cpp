#include "whale/ember/GpuParticle.h"

#include "whale/ember/MeshSdf.h"
#include "whale/math/Math.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace whale::ember {
namespace {

constexpr f32 kMinimumLifetime = 1.0e-4f;
constexpr u32 kAliveBit = 1u;

[[nodiscard]] Vec3 safe_normalize(const Vec3& value, const Vec3& fallback) {
    if (length_squared(value) <= kEpsilon) {
        return fallback;
    }
    return normalize(value);
}

// Same integer sequence in particles.glsl. Counter-based so a spawn only
// depends on (seed, serial) and never on GPU scheduling or earlier draws.
[[nodiscard]] u32 mix32(u32 value) {
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    value *= 0x846ca68bu;
    value ^= value >> 16u;
    return value;
}

[[nodiscard]] f32 lut_sample(const f32* lut, u32 samples, u32 channels, f32 time, u32 channel) {
    const f32 scaled = std::clamp(time, 0.0f, 1.0f) * static_cast<f32>(samples - 1u);
    const u32 index = static_cast<u32>(scaled);
    const u32 next = std::min(index + 1u, samples - 1u);
    const f32 local = scaled - static_cast<f32>(index);
    const f32 a = lut[index * channels + channel];
    const f32 b = lut[next * channels + channel];
    return a + (b - a) * local;
}

[[nodiscard]] Vec4 color_at(const GpuEmitterDesc& desc, f32 life) {
    return Vec4{lut_sample(desc.color_lut, kCurveSamples, 4, life, 0) * desc.tint_r,
                lut_sample(desc.color_lut, kCurveSamples, 4, life, 1) * desc.tint_g,
                lut_sample(desc.color_lut, kCurveSamples, 4, life, 2) * desc.tint_b,
                lut_sample(desc.color_lut, kCurveSamples, 4, life, 3) * desc.tint_a};
}

[[nodiscard]] f32 size_at(const GpuEmitterDesc& desc, f32 base, f32 life) {
    return base * lut_sample(desc.size_lut, kCurveSamples, 1, life, 0);
}

[[nodiscard]] Vec3 make_basis(const Vec3& axis, Vec3& tangent, Vec3& bitangent) {
    const Vec3 normalized = length_squared(axis) > kEpsilon ? normalize(axis) : Vec3::unit_y();
    const Vec3 reference = std::fabs(normalized.y) < 0.9f ? Vec3::unit_y() : Vec3::unit_x();
    tangent = normalize(cross(reference, normalized));
    if (length_squared(tangent) <= kEpsilon) {
        tangent = Vec3::unit_x();
    }
    bitangent = cross(normalized, tangent);
    return normalized;
}

} // namespace

GpuRng::GpuRng(u32 seed_lo, u32 seed_hi, u32 serial) {
    const u32 mixed = seed_lo ^ mix32(seed_hi ^ mix32(serial * 2u + 1u));
    state_ = mix32(mixed);
    if (state_ == 0u) {
        state_ = 0x9e3779b9u;
    }
}

u32 GpuRng::next_u32() {
    state_ = state_ * 1664525u + 1013904223u;
    return mix32(state_);
}

f32 GpuRng::next_f32() {
    return static_cast<f32>(next_u32() >> 8u) * (1.0f / 16777216.0f);
}

f32 GpuRng::range(f32 min_value, f32 max_value) {
    if (!(max_value > min_value)) {
        return min_value;
    }
    return min_value + (max_value - min_value) * next_f32();
}

Vec3 GpuRng::unit_vector() {
    const f32 z = 2.0f * next_f32() - 1.0f;
    const f32 azimuth = kTwoPi * next_f32();
    const f32 radius = std::sqrt(std::max(0.0f, 1.0f - z * z));
    return {radius * std::cos(azimuth), radius * std::sin(azimuth), z};
}

Vec3 GpuRng::point_in_sphere() {
    for (u32 attempt = 0; attempt < 64u; ++attempt) {
        const Vec3 candidate{2.0f * next_f32() - 1.0f, 2.0f * next_f32() - 1.0f, 2.0f * next_f32() - 1.0f};
        if (length_squared(candidate) <= 1.0f) {
            return candidate;
        }
    }
    return Vec3::zero();
}

Vec3 GpuRng::point_in_hemisphere(const Vec3& axis) {
    const Vec3 normalized = safe_normalize(axis, Vec3::unit_y());
    Vec3 point = point_in_sphere();
    if (dot(point, normalized) < 0.0f) {
        point = -point;
    }
    return point;
}

Vec3 GpuRng::point_in_box(const Vec3& extents) {
    return {range(-extents.x, extents.x), range(-extents.y, extents.y), range(-extents.z, extents.z)};
}

Vec3 GpuRng::point_in_disc(const Vec3& normal, f32 radius) {
    Vec3 tangent;
    Vec3 bitangent;
    (void)make_basis(normal, tangent, bitangent);
    const f32 distance = radius * std::sqrt(next_f32());
    const f32 angle = kTwoPi * next_f32();
    return tangent * (distance * std::cos(angle)) + bitangent * (distance * std::sin(angle));
}

Vec3 GpuRng::cone_direction(const Vec3& axis, f32 half_angle_radians) {
    Vec3 tangent;
    Vec3 bitangent;
    const Vec3 normalized = make_basis(axis, tangent, bitangent);
    const f32 cos_max = std::cos(std::clamp(half_angle_radians, 0.0f, kPi));
    const f32 cos_theta = 1.0f - next_f32() * (1.0f - cos_max);
    const f32 sin_theta = std::sqrt(std::max(0.0f, 1.0f - cos_theta * cos_theta));
    const f32 phi = kTwoPi * next_f32();
    return normalized * cos_theta + tangent * (sin_theta * std::cos(phi)) +
           bitangent * (sin_theta * std::sin(phi));
}

GpuEmitterDesc bake_emitter_desc(const particles::EmitterAsset& asset, const Mat4& transform, u64 seed,
                                 u32 id, u32 first_slot, u32 capacity, bool active) {
    GpuEmitterDesc desc;
    std::memcpy(desc.transform, transform.m, sizeof(desc.transform));

    desc.rate_min = asset.emission_rate.min;
    desc.rate_max = asset.emission_rate.max;
    desc.duration = asset.duration;
    desc.start_delay = asset.start_delay;

    desc.lifetime_min = asset.lifetime.min;
    desc.lifetime_max = asset.lifetime.max;
    desc.speed_min = asset.initial_speed.min;
    desc.speed_max = asset.initial_speed.max;

    desc.size_min = asset.initial_size.min;
    desc.size_max = asset.initial_size.max;
    desc.rotation_min = asset.rotation.min;
    desc.rotation_max = asset.rotation.max;

    desc.angular_min = asset.angular_velocity.min;
    desc.angular_max = asset.angular_velocity.max;
    desc.gravity_x = asset.gravity.x;
    desc.gravity_y = asset.gravity.y;

    desc.gravity_z = asset.gravity.z;
    desc.drag = asset.drag;
    const Vec3 direction = safe_normalize(asset.direction, Vec3::unit_y());
    desc.direction_x = direction.x;
    desc.direction_y = direction.y;

    desc.direction_z = direction.z;
    desc.extents_x = asset.shape_extents.x;
    desc.extents_y = asset.shape_extents.y;
    desc.extents_z = asset.shape_extents.z;

    desc.radius = asset.shape_radius;
    desc.cone_deg = asset.cone_angle_deg;
    desc.spread_deg = asset.spread_deg;
    desc.tint_r = asset.tint.x;

    desc.tint_g = asset.tint.y;
    desc.tint_b = asset.tint.z;
    desc.tint_a = asset.tint.w;
    desc.cull_distance = asset.cull_distance;
 // Friction is a renderer-side instance override; the asset format predates
 // it, so the baked default is frictionless.
    desc.friction = 0.0f;
    desc.looping = asset.looping ? 1u : 0u;

    desc.max_particles = std::max(1u, std::min(capacity, asset.max_particles));
    desc.sort_mode = static_cast<u32>(asset.sort_mode);
    desc.render_kind = static_cast<u32>(asset.render_mode);
    desc.shape = static_cast<u32>(asset.shape);
    desc.seed_lo = static_cast<u32>(seed & 0xFFFFFFFFull);

    desc.seed_hi = static_cast<u32>(seed >> 32u);
    desc.id = id;
    desc.first_slot = first_slot;
    desc.emit_active = active ? 1u : 0u;

    desc.burst_count = static_cast<u32>(std::min<usize>(asset.bursts.size(), 8u));
    for (u32 index = 0; index < desc.burst_count; ++index) {
        const particles::ParticleBurst& burst = asset.bursts[index];
        desc.bursts[index * 5u + 0u] = burst.time;
        desc.bursts[index * 5u + 1u] = static_cast<f32>(burst.count_min);
        desc.bursts[index * 5u + 2u] = static_cast<f32>(burst.count_max);
        desc.bursts[index * 5u + 3u] = static_cast<f32>(burst.cycles);
        desc.bursts[index * 5u + 4u] = burst.interval;
    }

    for (u32 index = 0; index < kCurveSamples; ++index) {
        const f32 life = static_cast<f32>(index) / static_cast<f32>(kCurveSamples - 1u);
        desc.size_lut[index] = asset.size_over_life.eval(life);
        const Vec4 color = asset.color_over_life.empty() ? asset.color_over_life.white().eval(life)
                                                         : asset.color_over_life.eval(life);
        desc.color_lut[index * 4u + 0u] = color.x;
        desc.color_lut[index * 4u + 1u] = color.y;
        desc.color_lut[index * 4u + 2u] = color.z;
        desc.color_lut[index * 4u + 3u] = color.w;
    }

    return desc;
}

void reset_emitter_state(GpuEmitterState& state, const GpuEmitterDesc& desc) {
    state = GpuEmitterState{};
    state.phase = desc.start_delay > 0.0f ? GpuParticlePhase::Delay : GpuParticlePhase::Emitting;
    state.start_delay_remaining = std::max(0.0f, desc.start_delay);
    state.bursts.reserve(desc.burst_count);
    for (u32 index = 0; index < desc.burst_count; ++index) {
        particles::ParticleBurst burst;
        burst.time = desc.bursts[index * 5u + 0u];
        burst.count_min = static_cast<u32>(desc.bursts[index * 5u + 1u]);
        burst.count_max = static_cast<u32>(desc.bursts[index * 5u + 2u]);
        burst.cycles = static_cast<u32>(desc.bursts[index * 5u + 3u]);
        burst.interval = desc.bursts[index * 5u + 4u];
        state.bursts.push_back(burst);
    }
    state.burst_fired.assign(state.bursts.size(), 0u);
}

GpuStepPlan plan_step(GpuEmitterState& state, const GpuEmitterDesc& desc, f32 dt) {
    GpuStepPlan plan;
    plan.dt = dt;
    if (!(dt > 0.0f)) {
        return plan;
    }
    if (state.phase == GpuParticlePhase::Complete || state.phase == GpuParticlePhase::Idle) {
        if (state.phase == GpuParticlePhase::Idle) {
            state.phase = GpuParticlePhase::Emitting;
        } else {
            return plan;
        }
    }

    f32 remaining = dt;
    u32 guard = 0u;
    auto push = [&](u32 count) {
        if (count == 0u || plan.batch_count >= kMaxEmitters) {
            return;
        }
 // Drop accounting is per-emitter at spawn time; the count here is the
 // requested amount and the simulator clamps it to the free capacity.
        GpuSpawnBatch& batch = plan.batches[plan.batch_count++];
        batch.emitter = desc.id;
        batch.first_serial = state.next_serial;
        batch.count = count;
        state.next_serial += count;
        state.spawned += count;
    };

    while (remaining > 1.0e-7f && guard < 64u) {
        ++guard;
        if (state.start_delay_remaining > 0.0f) {
            const f32 skipped = std::min(remaining, state.start_delay_remaining);
            state.start_delay_remaining -= skipped;
            remaining -= skipped;
            if (state.start_delay_remaining > 1.0e-6f) {
                break;
            }
            state.start_delay_remaining = 0.0f;
            state.phase = GpuParticlePhase::Emitting;
            continue;
        }

        if (desc.duration > 0.0f && state.emitter_time >= desc.duration - 1.0e-6f) {
            if (desc.looping != 0u) {
                state.emitter_time = 0.0f;
                state.accumulator = 0.0f;
                std::fill(state.burst_fired.begin(), state.burst_fired.end(), 0u);
                state.phase = GpuParticlePhase::Emitting;
                continue;
            }
            state.phase = GpuParticlePhase::Draining;
            break;
        }

        const f32 limit = desc.duration > 0.0f ? desc.duration - state.emitter_time : remaining;
        const f32 chunk = std::min(remaining, limit);
        const f32 previous_time = state.emitter_time;
        state.emitter_time += chunk;
        remaining -= chunk;

 // Discrete bursts first, matching the CPU particle module's order.
        for (usize index = 0; index < state.bursts.size(); ++index) {
            const particles::ParticleBurst& burst = state.bursts[index];
            u32& fired = state.burst_fired[index];
            if (burst.cycles != 0u && fired >= burst.cycles) {
                continue;
            }
            f32 trigger = burst.time + burst.interval * static_cast<f32>(fired);
            u32 burst_guard = 0u;
            while ((burst.cycles == 0u || fired < burst.cycles) && trigger <= state.emitter_time + 1.0e-6f &&
                   burst_guard < 256u) {
                ++burst_guard;
                if (trigger >= previous_time - 1.0e-6f) {
                    GpuRng rng(desc.seed_lo, desc.seed_hi,
                               static_cast<u32>(state.burst_cycles_fired + 0x50000000u));
                    const u32 span =
                        burst.count_max >= burst.count_min ? burst.count_max - burst.count_min + 1u : 1u;
                    push(burst.count_min + rng.next_u32() % span);
                    ++state.burst_cycles_fired;
                }
                ++fired;
                if (burst.interval <= 0.0f) {
                    break;
                }
                trigger = burst.time + burst.interval * static_cast<f32>(fired);
            }
        }

        if (desc.emit_active == 0u) {
            break;
        }

        GpuRng rate_rng(desc.seed_lo, desc.seed_hi,
                        static_cast<u32>(state.emitter_time * 1000.0f) ^ 0xA17E5u);
        const f32 rate = std::max(0.0f, rate_rng.range(desc.rate_min, desc.rate_max));
        state.accumulator += rate * chunk;
        const f32 whole = std::floor(state.accumulator);
        if (whole >= 1.0f) {
            state.accumulator -= whole;
            push(static_cast<u32>(whole));
        }

        if (desc.duration > 0.0f && state.emitter_time >= desc.duration - 1.0e-6f) {
            state.emitter_time = desc.duration;
            if (desc.looping != 0u) {
                state.emitter_time = 0.0f;
                state.accumulator = 0.0f;
                std::fill(state.burst_fired.begin(), state.burst_fired.end(), 0u);
                state.phase = GpuParticlePhase::Emitting;
            } else {
                state.phase = GpuParticlePhase::Draining;
            }
        }
    }
    return plan;
}

void spawn_particle(const GpuEmitterDesc& desc, const GpuRng& rng, u32 serial, GpuParticle& out) {
    GpuRng stream = rng;
    out = GpuParticle{};

    const f32 lifetime = std::max(kMinimumLifetime, stream.range(desc.lifetime_min, desc.lifetime_max));
    const f32 size_base = stream.range(desc.size_min, desc.size_max);
    const f32 rotation = radians(stream.range(desc.rotation_min, desc.rotation_max));
    const f32 angular = radians(stream.range(desc.angular_min, desc.angular_max));
    const f32 speed = std::max(0.0f, stream.range(desc.speed_min, desc.speed_max));
    const f32 seed01 = stream.next_f32();

    Vec3 local_position{0.0f, 0.0f, 0.0f};
    Vec3 local_direction{desc.direction_x, desc.direction_y, desc.direction_z};
    switch (static_cast<particles::EmissionShape>(desc.shape)) {
    case particles::EmissionShape::Point:
        break;
    case particles::EmissionShape::Sphere: {
        const Vec3 point = stream.point_in_sphere() * desc.radius;
        local_position = point;
        local_direction = safe_normalize(point, local_direction);
        break;
    }
    case particles::EmissionShape::Hemisphere: {
        const Vec3 axis = safe_normalize(local_direction, Vec3::unit_y());
        const Vec3 point = stream.point_in_hemisphere(axis) * desc.radius;
        local_position = point;
        local_direction = safe_normalize(point, axis);
        break;
    }
    case particles::EmissionShape::Box:
        local_position = stream.point_in_box({desc.extents_x, desc.extents_y, desc.extents_z});
        break;
    case particles::EmissionShape::Cone:
        local_direction = stream.cone_direction(local_direction, radians(desc.cone_deg));
        break;
    case particles::EmissionShape::Circle:
        local_position = stream.point_in_disc(local_direction, desc.radius);
        break;
    }

    const Mat4 transform = [&desc] {
        Mat4 matrix;
        std::memcpy(matrix.m, desc.transform, sizeof(matrix.m));
        return matrix;
    }();
    Vec3 direction = transform.transform_direction(local_direction);
    direction =
        safe_normalize(direction, safe_normalize(Vec3{desc.direction_x, desc.direction_y, desc.direction_z},
                                                 Vec3::unit_y()));
    if (desc.spread_deg > 0.0f) {
        direction = stream.cone_direction(direction, radians(desc.spread_deg));
    }
    direction = safe_normalize(direction, Vec3::unit_y());

    const Vec3 position = transform.transform_point(local_position);
    out.position_age = Vec4(position, 0.0f);
    out.velocity_life = Vec4(direction * speed, lifetime);
    out.color = Vec4{desc.tint_r, desc.tint_g, desc.tint_b, desc.tint_a};
    out.params = Vec4{size_base * size_at(desc, 1.0f, 0.0f), rotation, angular, seed01};
    out.ids[0] = serial;
    out.ids[1] = desc.id;
    out.ids[2] = kAliveBit;
    out.ids[3] = 0u;
 // The base size is carried as a float bit pattern in ids[3] so the update
 // pass can rescale from the curve without a second buffer.
    std::memcpy(&out.ids[3], &size_base, sizeof(f32));
}

void GpuParticleSim::configure(std::span<const GpuEmitterDesc> descs) {
    descs_.assign(descs.begin(), descs.end());
    slot_count_ = 0;
    for (const GpuEmitterDesc& desc : descs_) {
        slot_count_ = std::max(slot_count_, desc.first_slot + desc.max_particles);
    }
    if (slot_count_ > kMaxSorted) {
        slot_count_ = kMaxSorted;
    }
    emitter_states_.resize(descs_.size());
 // Volumes are bound by the host after configure(); a new configuration
 // starts with no mesh collider so a stale pointer can never survive a reload.
    sdf_volumes_.assign(descs_.size(), nullptr);
    for (usize index = 0; index < descs_.size(); ++index) {
        reset_emitter_state(emitter_states_[index], descs_[index]);
    }
    state_[0].assign(slot_count_, GpuParticle{});
    state_[1].assign(slot_count_, GpuParticle{});
    alive_.clear();
    sorted_.clear();
    current_ = 0;
    advance_accumulator_ = 0.0f;
    stats_ = GpuParticleStats{};
    stats_.slots = slot_count_;
}

void GpuParticleSim::restart() {
    for (usize index = 0; index < descs_.size(); ++index) {
        reset_emitter_state(emitter_states_[index], descs_[index]);
    }
    std::fill(state_[0].begin(), state_[0].end(), GpuParticle{});
    std::fill(state_[1].begin(), state_[1].end(), GpuParticle{});
    alive_.clear();
    sorted_.clear();
    current_ = 0;
    advance_accumulator_ = 0.0f;
    stats_ = GpuParticleStats{};
    stats_.slots = slot_count_;
}

const GpuEmitterDesc& GpuParticleSim::desc(u32 emitter) const {
    return descs_.at(emitter);
}

const GpuEmitterState& GpuParticleSim::emitter_state(u32 emitter) const {
    return emitter_states_.at(emitter);
}

void GpuParticleSim::set_depth_probe(DepthProbe probe, void* user) noexcept {
    depth_probe_ = probe;
    depth_user_ = user;
}

void GpuParticleSim::set_sdf_volume(u32 emitter, const MeshSdfVolume* volume) noexcept {
    if (emitter >= sdf_volumes_.size()) {
        return;
    }
    sdf_volumes_[emitter] = volume;
}

bool GpuParticleSim::has_sdf_volume(u32 emitter) const noexcept {
    return emitter < sdf_volumes_.size() && sdf_volumes_[emitter] != nullptr;
}

void GpuParticleSim::spawn_batches(const GpuStepPlan& plan) {
    std::vector<GpuParticle>& target = state_[current_];
    for (u32 batch_index = 0; batch_index < plan.batch_count; ++batch_index) {
        const GpuSpawnBatch& batch = plan.batches[batch_index];
        if (batch.emitter >= descs_.size()) {
            continue;
        }
        const GpuEmitterDesc& emitter = descs_[batch.emitter];
        for (u32 offset = 0; offset < batch.count; ++offset) {
            const u32 serial = batch.first_serial + offset;
            const u32 slot = serial % std::max(1u, emitter.max_particles);
            const u32 absolute = emitter.first_slot + slot;
            if (absolute >= slot_count_) {
                ++stats_.dropped;
                continue;
            }
            const GpuRng rng(emitter.seed_lo, emitter.seed_hi, serial);
            spawn_particle(emitter, rng, serial, target[absolute]);
        }
    }
}

void GpuParticleSim::step(const GpuStepPlan& plan, const GpuFrameView& view) {
    spawn_batches(plan);
    integrate_slots(plan.dt, view);
    rebuild_alive();
    sort_alive(view);
}

void GpuParticleSim::advance(f32 delta, const GpuFrameView& view) {
    if (!(delta > 0.0f) || !std::isfinite(delta) || descs_.empty()) {
        return;
    }
    advance_accumulator_ += delta;
    u32 steps = 0;
    while (advance_accumulator_ >= (1.0f / 60.0f) && steps < kMaxSubsteps) {
        GpuStepPlan combined;
        combined.dt = 1.0f / 60.0f;
        for (usize index = 0; index < descs_.size(); ++index) {
            const GpuStepPlan plan = plan_step(emitter_states_[index], descs_[index], combined.dt);
            for (u32 batch = 0; batch < plan.batch_count && combined.batch_count < kMaxSpawnBatches;
                 ++batch) {
                combined.batches[combined.batch_count++] = plan.batches[batch];
            }
        }
        step(combined, view);
        advance_accumulator_ -= 1.0f / 60.0f;
        ++steps;
    }
    if (steps >= kMaxSubsteps) {
        advance_accumulator_ = 0.0f;
    }
}

void GpuParticleSim::integrate_slots(f32 dt, const GpuFrameView& view) {
    const std::vector<GpuParticle>& source = state_[current_];
    std::vector<GpuParticle>& target = state_[current_ ^ 1u];
    target = source;

    stats_.killed = 0;
    for (u32 slot = 0; slot < slot_count_; ++slot) {
        GpuParticle& particle = target[slot];
        if (!particle.alive()) {
            continue;
        }
        const u32 emitter_index = particle.ids[1];
        if (emitter_index >= descs_.size()) {
            particle.set_alive(false);
            continue;
        }
        const GpuEmitterDesc& emitter = descs_[emitter_index];

        const f32 lifetime = std::max(kMinimumLifetime, particle.velocity_life.w);
        particle.position_age.w += dt;
        if (particle.position_age.w >= lifetime) {
            particle.set_alive(false);
            ++stats_.killed;
            continue;
        }

        Vec3 velocity = particle.velocity_life.xyz();
        const f32 damping = emitter.drag > 0.0f ? std::exp(-emitter.drag * dt) : 1.0f;
        velocity *= damping;
        velocity += Vec3{emitter.gravity_x, emitter.gravity_y, emitter.gravity_z} * dt;
        const Vec3 previous_position = particle.position_age.xyz();
        Vec3 position = previous_position + velocity * dt;

 // Plane collision.
        if (emitter.collision_mode == static_cast<u32>(CollisionMode::PlaneKill) ||
            emitter.collision_mode == static_cast<u32>(CollisionMode::PlaneBounce)) {
            if (position.y < emitter.plane_y) {
                if (emitter.collision_mode == static_cast<u32>(CollisionMode::PlaneKill)) {
                    particle.set_alive(false);
                    ++stats_.killed;
                    continue;
                }
                position.y = emitter.plane_y;
                velocity.y = std::fabs(velocity.y) * std::clamp(emitter.restitution, 0.0f, 1.0f);
                const f32 keep = 1.0f - std::clamp(emitter.friction, 0.0f, 1.0f);
                velocity.x *= keep;
                velocity.z *= keep;
            }
        }

 // Depth-buffer collision through the optional CPU probe. The probe gets
 // NDC coordinates and returns linear view depth; a particle behind the
 // opaque surface is killed or bounced along the view ray.
        if ((emitter.collision_mode == static_cast<u32>(CollisionMode::DepthKill) ||
             emitter.collision_mode == static_cast<u32>(CollisionMode::DepthBounce)) &&
            depth_probe_ != nullptr) {
            const Vec4 clip = view.projection * (view.view * Vec4{position, 1.0f});
            if (clip.w > 1.0e-5f) {
                const f32 ndc_x = clip.x / clip.w;
                const f32 ndc_y = clip.y / clip.w;
                const f32 surface = depth_probe_(depth_user_, ndc_x, ndc_y);
                const f32 particle_depth = clip.w;
                if (std::isfinite(surface) && surface > 0.0f && particle_depth > surface) {
                    if (emitter.collision_mode == static_cast<u32>(CollisionMode::DepthKill)) {
                        particle.set_alive(false);
                        ++stats_.killed;
                        continue;
                    }
                    const Vec3 to_particle = normalize(position - view.camera_position);
                    const f32 penetration = particle_depth - surface;
                    position -= to_particle * penetration;
                    const f32 vn = dot(velocity, to_particle);
                    velocity -= to_particle * ((1.0f + std::clamp(emitter.restitution, 0.0f, 1.0f)) * vn);
                    const f32 keep = 1.0f - std::clamp(emitter.friction, 0.0f, 1.0f);
                    const Vec3 normal_part = to_particle * dot(velocity, to_particle);
                    velocity = normal_part + (velocity - normal_part) * keep;
                }
            }
        }

 // SDF (plane or box) push-out. This is the same nearest-face resolve the
 // update shader performs for WHALE_COLLISION_SDF_*.
        if (emitter.collision_mode == static_cast<u32>(CollisionMode::SdfPlane) ||
            emitter.collision_mode == static_cast<u32>(CollisionMode::SdfBox)) {
            const EmberSdfPush push = ember_sdf_push_out(ember_sdf_from_emitter(emitter), position, velocity,
                                                         emitter.restitution, emitter.friction);
            if (push.hit) {
                position = push.position;
                velocity = push.velocity;
            }
        }

 // Voxel mesh SDF push-out. The volume is local to the emitter transform;
 // the sampler, gradient and response mirror shaders/glsl/include/mesh_sdf.glsl.
 // When the volume could not be built (an empty mesh, a degenerate grid, a device
 // with no compute), the convex-hull fallback resolves the same emitter's AABB so
 // a mesh collider never silently stops colliding.
        if (emitter.collision_mode == static_cast<u32>(CollisionMode::SdfMesh)) {
            const ember::MeshSdfVolume* volume =
                emitter_index < sdf_volumes_.size() ? sdf_volumes_[emitter_index] : nullptr;
            if (volume != nullptr) {
                Mat4 transform;
                std::memcpy(transform.m, emitter.transform, sizeof(transform.m));
                const MeshSdfPush push = mesh_sdf_push_out(*volume, transform, position,
                                                           velocity, emitter.restitution,
                                                           emitter.friction);
                if (push.hit) {
                    position = push.position;
                    velocity = push.velocity;
                }
            } else {
                const EmberSdfPush push = ember_sdf_push_out(
                    ember_sdf_convex_from_emitter(emitter), position, velocity,
                    emitter.restitution, emitter.friction);
                if (push.hit) {
                    position = push.position;
                    velocity = push.velocity;
                }
            }
        }

 // Distance cull, matching the update shader (`cull_distance > 0` only).
        if (emitter.cull_distance > 0.0f && length(position - view.camera_position) > emitter.cull_distance) {
            particle.set_alive(false);
            ++stats_.killed;
            continue;
        }

 // Near-plane guard, mirroring the update shader. At or behind the camera plane the
 // particle is killed; in front of the camera but inside the near plane it is pushed
 // out to the near plane and loses its inward normal velocity.
        const Vec4 near_clip = view.projection * (view.view * Vec4{position, 1.0f});
        if (near_clip.w <= 0.0f) {
 // Sub-frame CCD: if the particle was safely in front of the camera at
 // the start of the step, sweep its motion to the near plane instead
 // of letting a fast particle tunnel behind the camera and die.
            const Vec4 previous_clip = view.projection * (view.view * Vec4{previous_position, 1.0f});
            if (std::isfinite(previous_clip.w) && previous_clip.w > view.near_plane) {
                const f32 denominator = previous_clip.w - near_clip.w;
                if (denominator > 1.0e-9f) {
                    const f32 t = std::clamp((previous_clip.w - view.near_plane) / denominator, 0.0f, 1.0f);
                    position = previous_position + (position - previous_position) * t;
                    const Vec3 back{view.view.m[8], view.view.m[9], view.view.m[10]};
                    const Vec3 forward =
                        length_squared(back) > 1.0e-12f ? normalize(-back) : Vec3{0.0f, 0.0f, -1.0f};
                    const f32 inward = dot(velocity, forward);
                    if (inward < 0.0f) {
                        velocity -= forward * inward;
                    }
                    ++stats_.near_clamped;
                } else {
                    particle.set_alive(false);
                    ++stats_.killed;
                    continue;
                }
            } else {
                particle.set_alive(false);
                ++stats_.killed;
                continue;
            }
        }
        else if (near_clip.w < view.near_plane) {
 // Column 2 is the camera's world-space back axis; forward is its negation.
            const Vec3 back{view.view.m[8], view.view.m[9], view.view.m[10]};
            const Vec3 forward = length_squared(back) > 1.0e-12f ? normalize(-back) : Vec3{0.0f, 0.0f, -1.0f};
            position += forward * (view.near_plane - near_clip.w);
            const f32 inward = dot(velocity, forward);
            if (inward < 0.0f) {
                velocity -= forward * inward;
            }
        }

        if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z) ||
            !std::isfinite(velocity.x) || !std::isfinite(velocity.y) || !std::isfinite(velocity.z)) {
            particle.set_alive(false);
            ++stats_.killed;
            continue;
        }

        const f32 life = std::clamp(particle.position_age.w / lifetime, 0.0f, 1.0f);
        f32 size_base = 0.0f;
        std::memcpy(&size_base, &particle.ids[3], sizeof(f32));
        if (!std::isfinite(size_base) || size_base < 0.0f) {
            size_base = 0.0f;
        }

        particle.position_age = Vec4(position, particle.position_age.w);
        particle.velocity_life = Vec4(velocity, lifetime);
        particle.params = Vec4{size_at(emitter, size_base, life), particle.params.y + particle.params.z * dt,
                               particle.params.z, particle.params.w};
        particle.color = color_at(emitter, life);
    }

    current_ ^= 1u;
}

void GpuParticleSim::rebuild_alive() {
    alive_.clear();
    const std::vector<GpuParticle>& source = state_[current_];
    for (u32 slot = 0; slot < slot_count_; ++slot) {
        if (source[slot].alive()) {
            alive_.push_back(slot);
        }
    }
    stats_.alive = static_cast<u32>(alive_.size());

 // A draining emitter becomes complete once its last particle expires.
    for (usize index = 0; index < descs_.size(); ++index) {
        GpuEmitterState& state = emitter_states_[index];
        if (state.phase != GpuParticlePhase::Draining) {
            continue;
        }
        const u32 first = descs_[index].first_slot;
        const u32 last = std::min(slot_count_, first + descs_[index].max_particles);
        bool any_alive = false;
        for (u32 slot = first; slot < last; ++slot) {
            if (source[slot].alive()) {
                any_alive = true;
                break;
            }
        }
        if (!any_alive) {
            state.phase = GpuParticlePhase::Complete;
        }
    }
}

void GpuParticleSim::sort_alive(const GpuFrameView& view) {
    const std::vector<GpuParticle>& source = state_[current_];
    std::vector<GpuSortPair> pairs(alive_.size());
    for (usize index = 0; index < alive_.size(); ++index) {
        const u32 slot = alive_[index];
        const f32 distance = length(source[slot].position_age.xyz() - view.camera_position);
        pairs[index] = GpuSortPair{sort_key_for_depth(distance), slot};
    }
    bitonic_sort_cpu(pairs);
    sorted_.resize(pairs.size());
    for (usize index = 0; index < pairs.size(); ++index) {
        sorted_[index] = pairs[index].index;
    }
    stats_.sorted_pairs = static_cast<u32>(pairs.size());
    stats_.light_draws = 0;
    for (const GpuEmitterDesc& emitter : descs_) {
        if (emitter.render_kind == static_cast<u32>(RenderKind::Light)) {
            stats_.light_draws += std::min(emitter.max_particles, emitter.light_budget);
        }
    }
}

GpuParticleStats GpuParticleSim::stats() const noexcept {
    GpuParticleStats result = stats_;
    result.slots = slot_count_;
    result.spawned = 0;
    result.dropped = 0;
    for (const GpuEmitterState& state : emitter_states_) {
        result.spawned += state.spawned;
        result.dropped += state.dropped;
    }
    return result;
}

f32 GpuParticleSim::estimate_overdraw(const GpuFrameView& view) const {
    const std::vector<GpuParticle>& source = state_[current_];
    const f32 aspect = view.projection.m[5] != 0.0f && view.projection.m[0] != 0.0f
                           ? view.projection.m[5] / view.projection.m[0]
                           : 1.0f;
    f64 area = 0.0;
    for (u32 slot : alive_) {
        const GpuParticle& particle = source[slot];
        const Vec4 clip = view.projection * (view.view * Vec4{particle.position_age.xyz(), 1.0f});
        if (clip.w <= view.near_plane) {
            continue;
        }
        const f32 pixels = particle.params.x / (clip.w * 2.0f * view.projection.m[5]);
        if (!std::isfinite(pixels) || pixels <= 0.0f) {
            continue;
        }
        const f32 width = std::min(1.0f, pixels * aspect);
        const f32 height = std::min(1.0f, pixels);
        area += static_cast<f64>(width) * height;
    }
    return static_cast<f32>(area);
}

// Rounds `value` up to the next power of two, or returns 0 when the rounded
// value does not fit in u32 (that is, for a `value` above 2^31).
//
// ("Core: Made


// returns 0 for an exponent of 32 or more; Whale's bit-twiddling form reached the
// same answer only by unsigned wraparound, which is a different accident and not a
// contract. The exponent is now computed and tested the way the reference's is, so the answer
// is a decision rather than a wrap.
//
// The 0 is a refusal, not a size: a caller must not allocate or index with it.
u32 GpuParticleSim::next_power_of_two(u32 value) {
    if (value <= 1u) {
        return 1u;
    }
 // The exponent is the rounded-up log2: the position of the highest set bit of
 // value - 1, plus one. Counting it keeps the test below in the same units as
 // the reference's, and never shifts by 32 or more.
    u32 exponent = 0u;
    for (u32 probe = value - 1u; probe != 0u; probe >>= 1u) {
        ++exponent;
    }
    if (exponent >= 32u) {
        return 0u;
    }
    return 1u << exponent;
}

u32 GpuParticleSim::display_vertex_count(RenderKind kind) {
    switch (kind) {
    case RenderKind::Sprite:
        return 6;
    case RenderKind::Mesh:
        return 36;
    case RenderKind::Ribbon:
        return 6;
    case RenderKind::Light:
        return 6;
    }
    return 6;
}

u32 sort_key_for_depth(f32 distance) {
    if (!std::isfinite(distance) || distance < 0.0f) {
        distance = 0.0f;
    }
    u32 bits = 0;
    std::memcpy(&bits, &distance, sizeof(bits));
 // Ascending key = far to near, so a back-to-front pass draws in sorted
 // order without a reverse traversal.
    return 0xFFFFFFFFu - bits;
}

// The number of compare-exchange stages a bitonic sort of `count` elements runs.
// A count whose padded size does not fit in u32 is refused with 0 stages.
//
// The outer loop's `size <<= 1u` overflows at 2^31, which wraps to 0 and satisfies
// `0 <= padded` forever. Guarding on the *next* size bounds the walk by the padded
// value rather than by u32 itself, so the last stage is the one at `padded`.
u32 bitonic_stage_count(u32 count) {
    const u32 padded = GpuParticleSim::next_power_of_two(std::max(1u, count));
    if (padded == 0u || padded == 1u) {
        return 0u;
    }
    u32 stages = 0u;
    for (u32 size = 2u; size <= padded && size != 0u; size <<= 1u) {
        for (u32 stride = size >> 1u; stride > 0u; stride >>= 1u) {
            ++stages;
        }
    }
    return stages;
}

void bitonic_sort_cpu(std::span<GpuSortPair> pairs) {
    const u32 count = static_cast<u32>(pairs.size());
    if (count <= 1u) {
        return;
    }
 // A rounded count that does not fit is a refusal, not a size. Allocating with
 // it would hand the copy below an empty buffer to write `count` elements into.
    const u32 padded = GpuParticleSim::next_power_of_two(count);
    if (padded == 0u) {
        return;
    }
    std::vector<GpuSortPair> data(padded, GpuSortPair{0xFFFFFFFFu, 0u});
    std::copy(pairs.begin(), pairs.end(), data.begin());
    for (u32 size = 2; size <= padded; size <<= 1u) {
        for (u32 stride = size >> 1u; stride > 0; stride >>= 1u) {
            for (u32 index = 0; index < padded; ++index) {
                const u32 partner = index ^ stride;
                if (partner <= index) {
                    continue;
                }
                const bool ascending = (index & size) == 0u;
                GpuSortPair& a = data[index];
                GpuSortPair& b = data[partner];
                const bool a_before_b = a.key != b.key ? a.key < b.key : a.index < b.index;
                const bool swap = ascending ? !a_before_b : a_before_b;
                if (swap) {
                    std::swap(a, b);
                }
            }
        }
    }
    std::copy(data.begin(), data.begin() + static_cast<std::ptrdiff_t>(count), pairs.begin());
}

GpuDrawArgs build_draw_args(u32 alive, RenderKind kind, u32 light_budget) {
    GpuDrawArgs args;
    args.alive = alive;
    const u32 vertices = GpuParticleSim::display_vertex_count(kind);
    switch (kind) {
    case RenderKind::Sprite:
        args.sprite_vertices = alive * vertices;
        break;
    case RenderKind::Mesh:
        args.mesh_vertices = alive * vertices;
        break;
    case RenderKind::Ribbon:
        args.ribbon_vertices = alive * vertices;
        break;
    case RenderKind::Light:
        args.light_count = std::min(alive, light_budget);
        args.light_vertices = args.light_count * vertices;
        break;
    }
    return args;
}

// --- Ember lighting reference ------------------------------------------------

Vec3 mix_particle_shading(const Vec3& albedo, const Vec3& lit_radiance, f32 lit_weight,
                          f32 emissive) noexcept {
    const f32 weight = std::clamp(lit_weight, 0.0f, 1.0f);
    const f32 emit = std::max(emissive, 0.0f);
    return Vec3{albedo.x * (1.0f - weight) + lit_radiance.x * weight + albedo.x * emit,
                albedo.y * (1.0f - weight) + lit_radiance.y * weight + albedo.y * emit,
                albedo.z * (1.0f - weight) + lit_radiance.z * weight + albedo.z * emit};
}

f32 soft_depth_fade(f32 particle_view_depth, f32 scene_view_depth, f32 soft_distance) noexcept {
    if (!(soft_distance > 0.0f)) {
        return 1.0f;
    }
    return std::clamp((scene_view_depth - particle_view_depth) / soft_distance, 0.0f, 1.0f);
}

f32 shadow_factor(f32 receiver_depth, f32 occluder_depth, f32 bias) noexcept {
    if (!std::isfinite(receiver_depth) || !std::isfinite(occluder_depth)) {
        return 1.0f;
    }
    return occluder_depth + std::max(bias, 0.0f) < receiver_depth ? 0.0f : 1.0f;
}

// --- Ember SDF collision -----------------------------------------------------

namespace {

[[nodiscard]] f32 box_sdf_distance(const Vec3& point, const Vec3& center, const Vec3& half_extents) noexcept {
    const f32 qx = std::fabs(point.x - center.x) - std::max(half_extents.x, 0.0f);
    const f32 qy = std::fabs(point.y - center.y) - std::max(half_extents.y, 0.0f);
    const f32 qz = std::fabs(point.z - center.z) - std::max(half_extents.z, 0.0f);
    const f32 outside_x = std::max(qx, 0.0f);
    const f32 outside_y = std::max(qy, 0.0f);
    const f32 outside_z = std::max(qz, 0.0f);
    const f32 outside = std::sqrt(outside_x * outside_x + outside_y * outside_y + outside_z * outside_z);
    return outside + std::min(std::max(qx, std::max(qy, qz)), 0.0f);
}

[[nodiscard]] f32 emitter_axis(const GpuEmitterDesc& desc, u32 axis) noexcept {
    switch (axis) {
    case 0:
        return desc.transform[12];
    case 1:
        return desc.transform[13];
    default:
        return desc.transform[14];
    }
}

} // namespace

f32 EmberSdf::distance(const Vec3& point) const noexcept {
    if (kind == SdfKind::Plane) {
        return point.y - plane_y;
    }
 // The convex fallback is a box, so it shares the box distance. Its own kind
 // lets the caller (and a test) tell how the solid was derived.
    return box_sdf_distance(point, center, half_extents);
}

EmberSdf ember_sdf_from_emitter(const GpuEmitterDesc& desc) noexcept {
    EmberSdf sdf;
    if (desc.collision_mode == static_cast<u32>(CollisionMode::SdfBox)) {
        sdf.kind = SdfKind::Box;
        sdf.center = Vec3{emitter_axis(desc, 0u), emitter_axis(desc, 1u), emitter_axis(desc, 2u)};
        sdf.half_extents =
            Vec3{std::fabs(desc.extents_x), std::fabs(desc.extents_y), std::fabs(desc.extents_z)};
    } else {
        sdf.kind = SdfKind::Plane;
        sdf.plane_y = desc.plane_y;
    }
    return sdf;
}

EmberSdf ember_sdf_convex_from_emitter(const GpuEmitterDesc& desc) noexcept {
 // The mesh collider's voxel volume is authored in the emitter's local space, so its
 // AABB in that space is `extents` around the emitter's translation. When the volume
 // cannot be built, that AABB is the hull: a finite, conservative solid.
    EmberSdf sdf;
    sdf.kind = SdfKind::Convex;
    sdf.center = Vec3{emitter_axis(desc, 0u), emitter_axis(desc, 1u), emitter_axis(desc, 2u)};
    sdf.half_extents =
        Vec3{std::fabs(desc.extents_x), std::fabs(desc.extents_y), std::fabs(desc.extents_z)};
    if (sdf.half_extents.x <= 0.0f && sdf.half_extents.y <= 0.0f && sdf.half_extents.z <= 0.0f) {
 // A degenerate emitter has no extent to bound: fall back to the emitter's own
 // plane so the push-out is still finite.
        sdf.kind = SdfKind::Plane;
        sdf.plane_y = desc.plane_y;
    }
    return sdf;
}

EmberSdfPush ember_sdf_push_out(const EmberSdf& sdf, const Vec3& position, const Vec3& velocity,
                                f32 restitution, f32 friction) noexcept {
    EmberSdfPush result;
    result.position = position;
    result.velocity = velocity;
    if (sdf.distance(position) >= 0.0f) {
        return result;
    }
    const f32 bounce = std::clamp(restitution, 0.0f, 1.0f);
    const f32 keep = 1.0f - std::clamp(friction, 0.0f, 1.0f);
    if (sdf.kind == SdfKind::Plane) {
        result.hit = true;
        result.position.y = sdf.plane_y;
        result.velocity.y = std::fabs(velocity.y) * bounce;
        result.velocity.x = velocity.x * keep;
        result.velocity.z = velocity.z * keep;
        result.normal = Vec3::unit_y();
        return result;
    }

    const Vec3 half = Vec3{std::max(sdf.half_extents.x, 0.0f), std::max(sdf.half_extents.y, 0.0f),
                           std::max(sdf.half_extents.z, 0.0f)};
    const f32 qx = std::fabs(position.x - sdf.center.x) - half.x;
    const f32 qy = std::fabs(position.y - sdf.center.y) - half.y;
    const f32 qz = std::fabs(position.z - sdf.center.z) - half.z;
    f32* position_axis = nullptr;
    f32* velocity_axis = nullptr;
    f32 center_value = 0.0f;
    f32 half_value = 0.0f;
    u32 axis = 0u;
    if (qx >= qy && qx >= qz) {
        position_axis = &result.position.x;
        velocity_axis = &result.velocity.x;
        center_value = sdf.center.x;
        half_value = half.x;
        axis = 0u;
    } else if (qy >= qz) {
        position_axis = &result.position.y;
        velocity_axis = &result.velocity.y;
        center_value = sdf.center.y;
        half_value = half.y;
        axis = 1u;
    } else {
        position_axis = &result.position.z;
        velocity_axis = &result.velocity.z;
        center_value = sdf.center.z;
        half_value = half.z;
        axis = 2u;
    }
    const f32 sign = position_axis != nullptr && *position_axis >= center_value ? 1.0f : -1.0f;
    const f32 velocity_component = velocity_axis != nullptr ? *velocity_axis : 0.0f;
    result.hit = true;
 *position_axis = center_value + sign * half_value;
 // The normal component is reflected, exactly as the plane and mesh-SDF paths
 // reflect it: an inward component is reversed (and scaled by restitution) so the
 // particle leaves the solid, while an already-outward component keeps its
 // direction. The previous rule projected onto the outward normal with the scaled
 // inward magnitude, which handed a *negative* face an inward velocity and left the
 // particle re-penetrating every step.
 *velocity_axis = velocity_component < 0.0f ? -velocity_component * bounce
                                              : velocity_component;
    if (axis == 0u) {
        result.velocity.y = velocity.y * keep;
        result.velocity.z = velocity.z * keep;
    } else if (axis == 1u) {
        result.velocity.x = velocity.x * keep;
        result.velocity.z = velocity.z * keep;
    } else {
        result.velocity.x = velocity.x * keep;
        result.velocity.y = velocity.y * keep;
    }
    result.normal = Vec3{axis == 0u ? sign : 0.0f, axis == 1u ? sign : 0.0f, axis == 2u ? sign : 0.0f};
    return result;
}

const char* phase_name(GpuParticlePhase phase) noexcept {
    switch (phase) {
    case GpuParticlePhase::Idle:
        return "idle";
    case GpuParticlePhase::Delay:
        return "delay";
    case GpuParticlePhase::Emitting:
        return "emitting";
    case GpuParticlePhase::Draining:
        return "draining";
    case GpuParticlePhase::Complete:
        return "complete";
    }
    return "unknown";
}

const char* collision_mode_name(CollisionMode mode) noexcept {
    switch (mode) {
    case CollisionMode::None:
        return "none";
    case CollisionMode::PlaneKill:
        return "plane-kill";
    case CollisionMode::PlaneBounce:
        return "plane-bounce";
    case CollisionMode::DepthKill:
        return "depth-kill";
    case CollisionMode::DepthBounce:
        return "depth-bounce";
    case CollisionMode::SdfPlane:
        return "sdf-plane";
    case CollisionMode::SdfBox:
        return "sdf-box";
    case CollisionMode::SdfMesh:
        return "sdf-mesh";
    }
    return "unknown";
}

const char* render_kind_name(RenderKind kind) noexcept {
    switch (kind) {
    case RenderKind::Sprite:
        return "sprite";
    case RenderKind::Mesh:
        return "mesh";
    case RenderKind::Ribbon:
        return "ribbon";
    case RenderKind::Light:
        return "light";
    }
    return "unknown";
}

} // namespace whale::ember
