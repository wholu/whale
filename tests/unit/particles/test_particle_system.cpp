#include "whale/particles/ParticleSystem.h"
#include "test_framework.h"
#include "unit/particles/particle_test_utils.h"

#include <cmath>
#include <vector>

using namespace whale;
using namespace whale::particles;

TEST_CASE(particle_system_constant_emission_is_fixed_step) {
    EmitterAsset asset = particle_test::point_emitter();
    ParticleSystem system(asset, 7u);
    CHECK(system.active_count() == 0u);

    system.step(1.0f / 60.0f);
    CHECK(system.active_count() == 1u);
    system.step(1.0f / 60.0f);
    CHECK(system.active_count() == 2u);
    system.step(0.5f);
    CHECK(system.active_count() == 32u);
    CHECK(system.stats().spawned == 32u);
    CHECK_NEAR(system.emitter_time(), 0.53333336, 1.0e-5);
}

TEST_CASE(particle_system_seed_is_deterministic) {
    EmitterAsset asset = particle_test::point_emitter();
    asset.shape = EmissionShape::Sphere;
    asset.shape_radius = 2.0f;
    asset.initial_speed = ScalarRange{1.0f, 4.0f};
    asset.initial_size = ScalarRange{0.1f, 1.0f};
    asset.lifetime = ScalarRange{0.5f, 2.0f};

    ParticleSystem first(asset, 12345u);
    ParticleSystem second(asset, 12345u);
    ParticleSystem different(asset, 54321u);

    for (u32 frame = 0; frame < 30u; ++frame) {
        first.step(1.0f / 60.0f);
        second.step(1.0f / 60.0f);
        different.step(1.0f / 60.0f);
    }

    CHECK(first.particles() == second.particles());
    CHECK(!(first.particles() == different.particles()));
    CHECK(first.stats().spawned == second.stats().spawned);
}

TEST_CASE(particle_system_advance_uses_fixed_steps) {
    EmitterAsset asset = particle_test::point_emitter();
    asset.lifetime = ScalarRange{10.0f, 10.0f};

    ParticleSystem by_frame(asset, 99u);
    ParticleSystem by_accumulator(asset, 99u);

    by_frame.advance(1.0f / 60.0f);
    by_frame.advance(1.0f / 60.0f);
    by_accumulator.advance(2.0f / 60.0f);

    CHECK(by_frame.particles() == by_accumulator.particles());
    CHECK(by_frame.active_count() == 2u);
}

TEST_CASE(particle_system_large_frame_matches_subdivided_advance) {
    EmitterAsset asset = particle_test::point_emitter();
    asset.lifetime = ScalarRange{10.0f, 10.0f};

    ParticleSystem single(asset, 77u);
    ParticleSystem split(asset, 77u);
    single.advance(0.2f);
    split.advance(0.1f);
    split.advance(0.1f);

    CHECK(single.active_count() == split.active_count());
    CHECK(single.particles() == split.particles());
    CHECK_NEAR(single.emitter_time(), split.emitter_time(), 1.0e-6);
}

TEST_CASE(particle_system_time_scale_and_pause) {
    EmitterAsset asset = particle_test::point_emitter();
    ParticleSystem system(asset, 1u);

    system.set_time_scale(0.5f);
    system.advance(1.0f / 60.0f);
    CHECK(system.active_count() == 0u);
    system.advance(1.0f / 60.0f);
    CHECK(system.active_count() == 1u);

    system.set_playing(false);
    const usize frozen = system.active_count();
    const f32 time = system.emitter_time();
    for (u32 frame = 0; frame < 5u; ++frame) {
        system.advance(1.0f / 60.0f);
    }
    CHECK(system.active_count() == frozen);
    CHECK_NEAR(system.emitter_time(), time, 1.0e-6);

    system.set_playing(true);
    system.set_time_scale(1.0f);
    system.advance(1.0f / 60.0f);
    CHECK(system.active_count() > frozen);
}

TEST_CASE(particle_system_lifetime_and_capacity) {
    EmitterAsset asset = particle_test::point_emitter();
    asset.emission_rate = ScalarRange{100.0f, 100.0f};
    asset.lifetime = ScalarRange{0.1f, 0.1f};
    asset.max_particles = 1000u;
    ParticleSystem system(asset, 3u);

    system.step(0.2f);
    CHECK(system.active_count() == 20u);
    system.step(0.2f);
    // The previous twenty expired; twenty new ones were spawned.
    CHECK(system.active_count() == 20u);
    CHECK(system.stats().killed == 20u);

    asset.max_particles = 10u;
    ParticleSystem capped(asset, 3u);
    capped.step(0.2f);
    CHECK(capped.active_count() == 10u);
    CHECK(capped.stats().dropped == 10u);

    capped.set_max_particles_override(4u);
    capped.restart(true);
    capped.step(0.2f);
    CHECK(capped.active_count() == 4u);
}

TEST_CASE(particle_system_bursts_and_start_delay) {
    EmitterAsset asset = particle_test::point_emitter();
    asset.emission_rate = ScalarRange{0.0f, 0.0f};
    asset.lifetime = ScalarRange{10.0f, 10.0f};
    asset.bursts = {ParticleBurst{0.0f, 5u, 5u, 2u, 0.5f}};
    ParticleSystem system(asset, 42u);

    system.step(0.5f);
    CHECK(system.active_count() == 10u);
    CHECK(system.stats().burst_cycles_fired == 2u);

    ParticleSystem delayed(asset, 42u);
    delayed.restart(true);
    asset.start_delay = 0.5f;
    delayed.set_asset(asset);
    delayed.step(0.25f);
    CHECK(delayed.active_count() == 0u);
    delayed.step(0.25f);
    CHECK(delayed.active_count() == 0u);
    delayed.step(1.0f / 60.0f);
    CHECK(delayed.active_count() == 5u);

    ParticleSystem manual(asset, 42u);
    manual.burst(7u);
    CHECK(manual.active_count() == 7u);
    CHECK(manual.stats().manual_bursts == 1u);
}

TEST_CASE(particle_system_looping_duration) {
    EmitterAsset asset = particle_test::point_emitter();
    asset.duration = 1.0f;
    asset.looping = true;
    asset.emission_rate = ScalarRange{10.0f, 10.0f};
    asset.lifetime = ScalarRange{10.0f, 10.0f};
    ParticleSystem system(asset, 1u);

    system.step(0.5f);
    CHECK(system.active_count() == 5u);
    CHECK_NEAR(system.emitter_time(), 0.5, 1.0e-6);
    system.step(0.75f);
    // The emitter wrapped at 1.0 s and emitted 2.5 -> 2 particles in the new cycle.
    CHECK_NEAR(system.emitter_time(), 0.25, 1.0e-6);
    CHECK(system.active_count() == 12u);

    asset.looping = false;
    ParticleSystem once(asset, 1u);
    once.step(2.0f);
    CHECK(once.active_count() == 10u);
    CHECK_NEAR(once.emitter_time(), 1.0, 1.0e-6);
    once.step(1.0f);
    CHECK(once.active_count() == 10u);
}

TEST_CASE(particle_system_transform_and_shapes) {
    EmitterAsset asset = particle_test::point_emitter();
    asset.initial_speed = ScalarRange{2.0f, 2.0f};
    asset.direction = Vec3::unit_y();
    ParticleSystem system(asset, 5u);

    const Mat4 transform = Mat4::translation(Vec3{10.0f, 2.0f, 3.0f}) * Mat4::rotation_z(kHalfPi);
    system.set_transform(transform);
    system.step(1.0f / 60.0f);
    REQUIRE(system.active_count() == 1u);
    const Particle& particle = system.particles().front();
    CHECK_NEAR(particle.position.x, 10.0, 1.0e-4);
    CHECK_NEAR(particle.position.y, 2.0, 1.0e-4);
    CHECK_NEAR(particle.position.z, 3.0, 1.0e-4);
    CHECK_NEAR(particle.velocity.x, -2.0, 1.0e-4);
    CHECK_NEAR(particle.velocity.y, 0.0, 1.0e-4);

    EmitterAsset sphere = particle_test::point_emitter();
    sphere.shape = EmissionShape::Sphere;
    sphere.shape_radius = 2.0f;
    sphere.initial_speed = ScalarRange{0.0f, 0.0f};
    ParticleSystem sphere_system(sphere, 5u);
    sphere_system.step(1.0f / 60.0f);
    REQUIRE(sphere_system.active_count() == 1u);
    CHECK(length(sphere_system.particles().front().position) <= 2.0f + 1.0e-4f);

    EmitterAsset box = particle_test::point_emitter();
    box.shape = EmissionShape::Box;
    box.shape_extents = Vec3{1.0f, 2.0f, 3.0f};
    ParticleSystem box_system(box, 5u);
    box_system.step(1.0f / 60.0f);
    REQUIRE(box_system.active_count() == 1u);
    const Vec3 box_position = box_system.particles().front().position;
    CHECK(std::fabs(box_position.x) <= 1.0f);
    CHECK(std::fabs(box_position.y) <= 2.0f);
    CHECK(std::fabs(box_position.z) <= 3.0f);

    EmitterAsset cone = particle_test::point_emitter();
    cone.shape = EmissionShape::Cone;
    cone.cone_angle_deg = 30.0f;
    cone.direction = Vec3::unit_y();
    cone.initial_speed = ScalarRange{1.0f, 1.0f};
    ParticleSystem cone_system(cone, 5u);
    cone_system.step(1.0f / 60.0f);
    REQUIRE(cone_system.active_count() == 1u);
    const Vec3 cone_direction = normalize(cone_system.particles().front().velocity);
    CHECK(dot(cone_direction, Vec3::unit_y()) >= std::cos(radians(30.0f)) - 1.0e-4f);

    EmitterAsset circle = particle_test::point_emitter();
    circle.shape = EmissionShape::Circle;
    circle.shape_radius = 1.0f;
    circle.direction = Vec3::unit_y();
    ParticleSystem circle_system(circle, 5u);
    circle_system.step(1.0f / 60.0f);
    REQUIRE(circle_system.active_count() == 1u);
    const Vec3 circle_position = circle_system.particles().front().position;
    CHECK_NEAR(dot(circle_position, Vec3::unit_y()), 0.0, 1.0e-5);
    CHECK(length(circle_position) <= 1.0f + 1.0e-4f);
}

TEST_CASE(particle_system_restart_and_seed_controls) {
    EmitterAsset asset = particle_test::point_emitter();
    ParticleSystem system(asset, 11u);
    system.step(1.0f / 60.0f);
    REQUIRE(system.active_count() == 1u);

    system.restart(true);
    CHECK(system.active_count() == 0u);
    CHECK(system.seed() == 11u);
    CHECK(system.stats().spawned == 0u);
    system.step(1.0f / 60.0f);
    CHECK(system.active_count() == 1u);

    const u64 previous = system.effective_seed();
    system.restart(false);
    CHECK(system.effective_seed() != previous);

    system.set_seed(11u);
    CHECK(system.seed() == 11u);
    CHECK(system.active_count() == 0u);
}
