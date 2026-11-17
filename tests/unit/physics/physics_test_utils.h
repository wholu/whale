#pragma once

#include "whale/physics/PhysicsWorld.h"
#include "test_framework.h"

#include <cmath>
#include <memory>

namespace physics_test {

inline whale::physics::PhysicsConfig fast_config() {
    whale::physics::PhysicsConfig config;
    config.max_bodies = 4096;
    config.max_body_pairs = 4096;
    config.max_contact_constraints = 1024;
    config.temp_allocator_bytes = 16u * 1024u * 1024u;
    config.worker_threads = 1;
    return config;
}

inline std::unique_ptr<whale::physics::PhysicsWorld> make_world(
    const whale::physics::PhysicsConfig& config = fast_config()) {
    return whale::physics::PhysicsWorld::create(config);
}

inline whale::physics::BodyHandle add_box(whale::physics::PhysicsWorld& world, const whale::Vec3& half_extents,
                                        const whale::Vec3& position, whale::physics::MotionType motion,
                                        whale::physics::Layer layer, whale::u64 user_data, bool sensor = false,
                                        whale::f32 friction = 0.6f) {
    whale::physics::BodyDesc desc;
    desc.shape = whale::physics::ShapeDesc::box(half_extents);
    desc.position = position;
    desc.motion = motion;
    desc.layer = layer;
    desc.user_data = user_data;
    desc.sensor = sensor;
    desc.friction = friction;
    return world.create_body(desc);
}

inline bool near(whale::f32 a, whale::f32 b, whale::f32 epsilon = 1.0e-3f) {
    return std::fabs(a - b) <= epsilon;
}

inline whale::u64 make_user(whale::u64 value) { return value + 1; }

} // namespace physics_test
