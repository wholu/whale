#pragma once

// The destruction tests' shared helpers, moved out of test_destruction_depth.cpp by the
// module-layout split lane. Every unit includes this header, so a helper is defined once and
// no unit carries a copy it does not call.
//
// The definitions are byte-identical to the ones they came from, modulo the `inline` the
// header adds (proved by build/verify_destruction_split.py); nothing else changed.

#include "whale/physics/DestructibleComponent.h"
#include "whale/physics/DestructionSystem.h"
#include "whale/physics/FractureAsset.h"
#include "whale/physics/FractureGenerator.h"
#include "whale/scene/Scene.h"
#include "whale/scene/Serialization.h"
#include "physics_test_utils.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace whale;


[[nodiscard]] inline std::unique_ptr<PhysicsWorld> zero_gravity_world() {
    PhysicsConfig config = fast_config();
    config.gravity = Vec3{0.0f, 0.0f, 0.0f};
    return make_world(config);
}

[[nodiscard]] inline BodyHandle add_mass_box(PhysicsWorld& world, const Vec3& position, f32 mass, u64 user_data) {
    BodyDesc desc;
    desc.shape = ShapeDesc::box(Vec3{0.5f, 0.5f, 0.5f});
    desc.motion = MotionType::Dynamic;
    desc.layer = Layer::Dynamic;
    desc.position = position;
    desc.mass = mass;
    desc.user_data = user_data;
    return world.create_body(desc);
}

[[nodiscard]] inline DestructibleSettings firm_settings() {
    DestructibleSettings settings;
    settings.health = 1000.0f;
    settings.impact_threshold = 2.0f;
    settings.damage_per_impulse = 1.0f;
    settings.break_impulse = 0.0f;
    settings.max_live_debris = 64;
    settings.debris_lifetime = 0.0f;
    settings.eviction_distance = 0.0f;
    settings.sleep_grace = 0.0f;
    settings.evict_when_asleep = false;
    settings.allow_secondary_fracture = true;
    settings.chunk_health_per_kg = 40.0f;
    return settings;
}

[[nodiscard]] inline bool exact_vec(const Vec3& a, const Vec3& b) {
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

[[nodiscard]] inline bool exact_quat(const Quat& a, const Quat& b) {
    return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
}

[[nodiscard]] inline ContactEvent make_contact(u64 user_a, u64 user_b, f32 impulse,
                                        const Vec3& point = Vec3{},
                                        const Vec3& normal = Vec3{0.0f, 1.0f, 0.0f}) {
    ContactEvent event;
    event.user_a = user_a;
    event.user_b = user_b;
    event.phase = ContactPhase::Added;
    event.point = point;
    event.normal = normal;
    event.impulse = impulse;
    event.contact_points = 1;
    return event;
}

struct ReplayState {
    std::vector<u64> serials;
    std::vector<u32> chunk_ids;
    std::vector<u8> depths;
    std::vector<Vec3> positions;
    std::vector<Quat> rotations;
    std::vector<Vec3> velocities;
    std::vector<f32> masses;
    u32 break_events = 0;
    u32 fracture_events = 0;
    f32 total_live_mass = 0.0f;
};

[[nodiscard]] inline ReplayState run_field_replay() {
    auto world = zero_gravity_world();
    DestructionSystem destruction(*world, 12);

    FractureGenerationParams params;
    params.half_extents = Vec3{1.0f, 0.5f, 0.5f};
    params.seed = 99;
    params.chunk_budget = 12;
    params.density = 120.0f;
    params.hierarchy_children = 2;
    params.break_threshold = 500.0f;
    params.pattern = FracturePattern::Slab;
    const FractureGenerationResult generated = generate_fracture(params);
    if (!generated.ok) {
        return {};
    }
    const u64 hash = destruction.register_asset(generated.asset);
    if (hash == 0) {
        return {};
    }

    DestructibleSettings settings = firm_settings();
    settings.break_impulse = 1.5f;
    settings.max_live_debris = 12;
    settings.chunk_health_per_kg = 0.5f;

    const BodyHandle body = add_mass_box(*world, Vec3{0.0f, 2.0f, 0.0f}, 12.0f, 1);
    const DestructibleHandle handle = destruction.create(body, hash, settings, 1);
    if (!handle.valid()) {
        return {};
    }
    if (!destruction.break_now(handle, Vec3{0.0f, 2.0f, 0.0f})) {
        return {};
    }

    world->flush_before_step();
    for (int step = 0; step < 40; ++step) {
        if (step == 3 || step == 17 || step == 29) {
            RadialField field;
            field.center = Vec3{0.0f, 2.0f, 0.0f};
            field.radius = 4.0f;
            field.impulse = 90.0f;
            field.damage_scale = 1.0f;
            field.upward_bias = 0.15f;
            (void)destruction.apply_radial_field(field);
        }
        world->update(1.0f / 60.0f);
        world->flush_after_step();
        world->flush_before_step();
        destruction.update(1.0f / 60.0f, Vec3{0.0f, 2.0f, 0.0f});
    }

    ReplayState state;
    state.break_events = static_cast<u32>(destruction.take_break_events().size());
    state.fracture_events = static_cast<u32>(destruction.take_fracture_events().size());
    state.total_live_mass = destruction.live_debris_mass_total();
    for (const DebrisSnapshot& snapshot : destruction.snapshots()) {
        state.serials.push_back(snapshot.serial);
        state.chunk_ids.push_back(snapshot.chunk_id);
        state.depths.push_back(snapshot.depth);
        state.positions.push_back(snapshot.position);
        state.rotations.push_back(snapshot.rotation);
        const BodyState body_state = world->get_body_state(snapshot.body);
        state.velocities.push_back(body_state.linear_velocity);
        state.masses.push_back(body_state.mass);
    }
    return state;
}


