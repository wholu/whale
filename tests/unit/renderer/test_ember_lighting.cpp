// Ember lit-sprite, shadow, soft-depth and SDF collision contract tests.
// These pin the equations the lit sprite shader uses; the CPU helpers in
// engine/ember are the parity oracle and stay graphics-independent.

#include "whale/ember/GpuParticle.h"
#include "whale/renderer/ember/Ember.h"

#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <limits>

using namespace whale;
using namespace whale::ember;

namespace {

particles::EmitterAsset make_asset(const char* name, u32 capacity) {
    particles::EmitterAsset asset;
    asset.name = name;
    asset.max_particles = capacity;
    asset.emission_rate = {0.0f, 0.0f};
    asset.lifetime = {1.0f, 1.0f};
    asset.initial_size = {0.2f, 0.2f};
    asset.gravity = Vec3{0.0f, 0.0f, 0.0f};
    asset.duration = 0.0f;
    return asset;
}

GpuEmitterDesc make_desc(const particles::EmitterAsset& asset, const Mat4& transform,
                         u32 capacity = 16u) {
    return bake_emitter_desc(asset, transform, 9u, 0u, 0u, capacity, true);
}

GpuFrameView make_view() {
    GpuFrameView view;
    view.view = Mat4::identity();
    view.projection = Mat4::identity();
    view.camera_position = Vec3{0.0f, 0.0f, 0.0f};
    view.near_plane = 0.1f;
    view.far_plane = 100.0f;
    return view;
}

} // namespace

TEST_CASE(ember_lit_particle_energy_bounds) {
    const Vec3 albedo{0.35f, 0.7f, 1.0f};
    const Vec3 lit_radiance{2.0f, 1.4f, 0.6f};

    // Unlit path: weight and emission zero reproduce the input byte-for-byte
    // at the mix level.
    const Vec3 unlit = mix_particle_shading(albedo, lit_radiance, 0.0f, 0.0f);
    CHECK_NEAR(unlit.x, albedo.x, 1.0e-7f);
    CHECK_NEAR(unlit.y, albedo.y, 1.0e-7f);
    CHECK_NEAR(unlit.z, albedo.z, 1.0e-7f);

    // Fully lit with zero radiance is black; fully unlit with emissive adds
    // exactly albedo * emissive.
    const Vec3 black = mix_particle_shading(albedo, Vec3{0.0f, 0.0f, 0.0f}, 1.0f, 0.0f);
    CHECK_NEAR(black.x, 0.0f, 1.0e-7f);
    CHECK_NEAR(black.y, 0.0f, 1.0e-7f);
    CHECK_NEAR(black.z, 0.0f, 1.0e-7f);
    const Vec3 emissive = mix_particle_shading(albedo, Vec3{0.0f, 0.0f, 0.0f}, 0.0f, 0.5f);
    CHECK_NEAR(emissive.x, albedo.x * 1.5f, 1.0e-7f);
    CHECK_NEAR(emissive.y, albedo.y * 1.5f, 1.0e-7f);
    CHECK_NEAR(emissive.z, albedo.z * 1.5f, 1.0e-7f);

    // The lit weight is a convex blend: for any weight the result stays inside
    // the [0, albedo + emissive] envelope and is never negative.
    for (u32 step = 0; step <= 8u; ++step) {
        const f32 weight = static_cast<f32>(step) / 8.0f;
        const Vec3 value = mix_particle_shading(albedo, lit_radiance, weight, 0.0f);
        CHECK(value.x >= 0.0f);
        CHECK(value.y >= 0.0f);
        CHECK(value.z >= 0.0f);
        CHECK(value.x <= std::max(albedo.x, lit_radiance.x) + 1.0e-6f);
        CHECK(value.y <= std::max(albedo.y, lit_radiance.y) + 1.0e-6f);
        CHECK(value.z <= std::max(albedo.z, lit_radiance.z) + 1.0e-6f);
    }
}

TEST_CASE(ember_shadow_factor_is_binary) {
    // Occluder in front of the receiver (with bias) means fully shadowed.
    CHECK_NEAR(shadow_factor(0.60f, 0.40f, 0.01f), 0.0f, 1.0e-7f);
    // Occluder behind the receiver means fully lit.
    CHECK_NEAR(shadow_factor(0.40f, 0.60f, 0.01f), 1.0f, 1.0e-7f);
    // The bias can only remove an occluder, never add one.
    CHECK_NEAR(shadow_factor(0.405f, 0.400f, 0.01f), 1.0f, 1.0e-7f);
    CHECK_NEAR(shadow_factor(0.500f, 0.400f, 0.0f), 0.0f, 1.0e-7f);
    // Invalid depth falls back to fully lit.
    CHECK_NEAR(shadow_factor(std::nanf(""), 0.2f, 0.0f), 1.0f, 1.0e-7f);
}

TEST_CASE(ember_soft_depth_fade_is_monotonic) {
    const f32 soft = 0.5f;
    const f32 scene = 4.0f;
    f32 previous = -1.0f;
    for (u32 step = 0; step <= 20u; ++step) {
        const f32 particle_depth = 4.4f - 0.4f * static_cast<f32>(step) / 20.0f;
        const f32 fade = soft_depth_fade(particle_depth, scene, soft);
        CHECK(fade >= 0.0f);
        CHECK(fade <= 1.0f);
        if (step > 0u) {
            CHECK(fade >= previous - 1.0e-6f);
        }
        previous = fade;
    }
    CHECK_NEAR(soft_depth_fade(3.5f, scene, soft), 1.0f, 1.0e-6f);
    CHECK_NEAR(soft_depth_fade(4.0f, scene, soft), 0.0f, 1.0e-6f);
    CHECK_NEAR(soft_depth_fade(4.5f, scene, soft), 0.0f, 1.0e-6f);
    CHECK_NEAR(soft_depth_fade(3.75f, scene, soft), 0.5f, 1.0e-6f);
    CHECK_NEAR(soft_depth_fade(3.75f, scene, 0.0f), 1.0f, 1.0e-6f);
}

TEST_CASE(ember_sdf_plane_push_out) {
    particles::EmitterAsset asset = make_asset("sdf-plane", 8u);
    GpuEmitterDesc desc = make_desc(asset, Mat4::identity());
    desc.collision_mode = static_cast<u32>(CollisionMode::SdfPlane);
    desc.plane_y = 0.0f;
    desc.restitution = 0.5f;

    const EmberSdf sdf = ember_sdf_from_emitter(desc);
    CHECK(sdf.kind == SdfKind::Plane);
    const EmberSdfPush push =
        ember_sdf_push_out(sdf, Vec3{1.0f, -0.5f, 2.0f}, Vec3{0.0f, -2.0f, 0.0f}, 0.5f);
    CHECK(push.hit);
    CHECK_NEAR(push.position.y, 0.0f, 1.0e-6f);
    CHECK_NEAR(push.position.x, 1.0f, 1.0e-6f);
    CHECK_NEAR(push.velocity.y, 1.0f, 1.0e-6f);
    CHECK_NEAR(push.normal.y, 1.0f, 1.0e-6f);

    const EmberSdfPush clear =
        ember_sdf_push_out(sdf, Vec3{1.0f, 0.5f, 2.0f}, Vec3{0.0f, 1.0f, 0.0f}, 0.5f);
    CHECK(!clear.hit);
    CHECK_NEAR(clear.position.y, 0.5f, 1.0e-6f);
    CHECK_NEAR(clear.velocity.y, 1.0f, 1.0e-6f);
}

TEST_CASE(ember_sdf_box_push_out) {
    particles::EmitterAsset asset = make_asset("sdf-box", 8u);
    const Mat4 transform = Mat4::translation(Vec3{0.0f, 1.0f, 0.0f});
    GpuEmitterDesc desc = make_desc(asset, transform);
    desc.collision_mode = static_cast<u32>(CollisionMode::SdfBox);
    desc.extents_x = 1.0f;
    desc.extents_y = 0.5f;
    desc.extents_z = 2.0f;
    desc.restitution = 0.25f;

    const EmberSdf sdf = ember_sdf_from_emitter(desc);
    CHECK(sdf.kind == SdfKind::Box);
    CHECK_NEAR(sdf.center.x, 0.0f, 1.0e-6f);
    CHECK_NEAR(sdf.center.y, 1.0f, 1.0e-6f);
    CHECK(sdf.distance(Vec3{0.0f, 1.0f, 0.0f}) < 0.0f);
    CHECK(sdf.distance(Vec3{2.0f, 1.0f, 0.0f}) > 0.0f);

    // Nearest face is +X: push to x = 1. The component is already outward, so it is
    // kept as it is; the mesh-SDF path (the reference this rule now matches) also
    // leaves an outward component untouched and reverses an inward one.
    const EmberSdfPush push =
        ember_sdf_push_out(sdf, Vec3{0.9f, 1.0f, 0.0f}, Vec3{1.0f, 0.0f, 0.0f}, 0.25f);
    CHECK(push.hit);
    CHECK_NEAR(push.position.x, 1.0f, 1.0e-6f);
    CHECK_NEAR(push.velocity.x, 1.0f, 1.0e-6f);
    CHECK_NEAR(push.normal.x, 1.0f, 1.0e-6f);

    // A negative face is the case the previous rule got wrong: the particle is inside
    // and moving toward -Y, so the bounce must send it +Y rather than back into the
    // solid. The old rule handed it -0.125, which re-penetrated every step.
    const EmberSdfPush upwards =
        ember_sdf_push_out(sdf, Vec3{0.2f, 0.75f, 0.0f}, Vec3{0.0f, -1.0f, 0.0f}, 0.25f);
    CHECK(upwards.hit);
    CHECK_NEAR(upwards.position.y, 0.5f, 1.0e-5f);
    CHECK(upwards.velocity.y > 0.0f);
    CHECK_NEAR(upwards.velocity.y, 0.25f, 1.0e-5f);
    CHECK_NEAR(upwards.normal.y, -1.0f, 1.0e-5f);

    // Outside the box is untouched.
    const EmberSdfPush clear =
        ember_sdf_push_out(sdf, Vec3{1.5f, 1.0f, 0.0f}, Vec3{-1.0f, 0.0f, 0.0f}, 0.25f);
    CHECK(!clear.hit);
    CHECK_NEAR(clear.position.x, 1.5f, 1.0e-6f);
}

// The convex-hull fallback: a mesh emitter whose volume could not be built still
// resolves to a finite solid - its own AABB - so the CPU reference pushes particles
// out of it instead of letting them pass. closes the convex-hull fallback
// Whale's own mesh-SDF gap recorded.
TEST_CASE(ember_sdf_convex_fallback_for_a_mesh_without_a_volume) {
    particles::EmitterAsset asset = make_asset("sdf-convex", 16u);
    const Mat4 transform = Mat4::translation(Vec3{0.0f, 1.0f, 0.0f});
    GpuEmitterDesc desc = make_desc(asset, transform);
    desc.collision_mode = static_cast<u32>(CollisionMode::SdfMesh);
    desc.extents_x = 1.0f;
    desc.extents_y = 0.5f;
    desc.extents_z = 2.0f;
    desc.restitution = 0.25f;
    desc.friction = 0.0f;

    const EmberSdf hull = ember_sdf_convex_from_emitter(desc);
    CHECK(hull.kind == SdfKind::Convex);
    CHECK_NEAR(hull.center.x, 0.0f, 1.0e-6f);
    CHECK_NEAR(hull.center.y, 1.0f, 1.0e-6f);
    CHECK_NEAR(hull.center.z, 0.0f, 1.0e-6f);
    CHECK(hull.distance(Vec3{0.0f, 1.0f, 0.0f}) < 0.0f);
    CHECK(hull.distance(Vec3{0.0f, 1.6f, 0.0f}) > 0.0f);

    // Nearest face is -Y: push to y = 0.5 and reflect the inward velocity outward.
    const EmberSdfPush push =
        ember_sdf_push_out(hull, Vec3{0.0f, 0.75f, 0.0f}, Vec3{0.0f, -1.0f, 0.0f}, 0.5f);
    CHECK(push.hit);
    CHECK_NEAR(push.position.y, 0.5f, 1.0e-5f);
    CHECK(push.velocity.y > 0.0f);
    CHECK_NEAR(push.velocity.y, 0.5f, 1.0e-5f);
    CHECK_NEAR(push.normal.y, -1.0f, 1.0e-5f);

    // Outside the hull is untouched, so the fallback never invents a collision.
    const EmberSdfPush clear =
        ember_sdf_push_out(hull, Vec3{0.0f, 3.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}, 0.5f);
    CHECK(!clear.hit);

    // A degenerate emitter (no extents at all) falls back to its plane so the
    // push-out stays finite rather than becoming an empty box.
    GpuEmitterDesc flat = desc;
    flat.extents_x = 0.0f;
    flat.extents_y = 0.0f;
    flat.extents_z = 0.0f;
    flat.plane_y = 0.25f;
    const EmberSdf flat_hull = ember_sdf_convex_from_emitter(flat);
    CHECK(flat_hull.kind == SdfKind::Plane);
    CHECK_NEAR(flat_hull.plane_y, 0.25f, 1.0e-6f);
}

// A mesh emitter with no volume in the CPU reference pushes its particles out of the
// convex fallback instead of letting them through.
TEST_CASE(ember_sdf_simulation_uses_the_convex_fallback_without_a_volume) {
    particles::EmitterAsset asset = make_asset("sdf-convex-sim", 32u);
    GpuEmitterDesc desc = make_desc(asset, Mat4::translation(Vec3{0.0f, 0.0f, 0.0f}));
    desc.collision_mode = static_cast<u32>(CollisionMode::SdfMesh);
    desc.extents_x = 0.5f;
    desc.extents_y = 0.5f;
    desc.extents_z = 0.5f;
    desc.max_particles = 1u;
    desc.emit_active = 1u;
    desc.restitution = 0.25f;

    ember::GpuParticleSim sim;
    sim.configure(std::span<const GpuEmitterDesc>(&desc, 1u));
    // No volume is bound: this is the case the fallback exists for. configure() clears
    // every binding, so nothing needs to be unbound here.
    REQUIRE(!sim.has_sdf_volume(0u));
    sim.restart();

    ember::GpuFrameView view;
    view.camera_position = Vec3{0.0f, 0.0f, 5.0f};
    view.near_plane = 0.1f;
    view.far_plane = 100.0f;
    sim.advance(1.0f / 60.0f, view);

    // Every live particle sits outside the hull: the simulation resolved the
    // fallback rather than ignoring the emitter.
    const auto& particles = sim.particles();
    for (const ember::GpuParticle& particle : particles) {
        if (!particle.alive()) {
            continue;
        }
        const Vec3 position{particle.position_age.x, particle.position_age.y,
                            particle.position_age.z};
        CHECK(length(position) <= 0.5f + 1.0e-3f);
    }
}

TEST_CASE(ember_sdf_simulation_keeps_particles_outside) {
    particles::EmitterAsset asset = make_asset("sdf-sim", 32u);
    GpuEmitterDesc desc = make_desc(asset, Mat4::translation(Vec3{0.0f, 0.0f, 0.0f}));
    desc.collision_mode = static_cast<u32>(CollisionMode::SdfBox);
    desc.extents_x = 0.5f;
    desc.extents_y = 0.5f;
    desc.extents_z = 0.5f;
    desc.max_particles = 1u;
    desc.first_slot = 0u;
    desc.emit_active = 0u;

    GpuParticleSim sim;
    sim.configure(std::span<const GpuEmitterDesc>(&desc, 1u));
    sim.restart();
    std::vector<GpuParticle>& particles = sim.mutable_particles();
    REQUIRE(!particles.empty());
    particles[0] = GpuParticle{};
    particles[0].position_age = Vec4{0.6f, 0.0f, 0.0f, 0.0f};
    particles[0].velocity_life = Vec4{1.0f, 0.0f, 0.0f, 1.0f};
    particles[0].params = Vec4{0.2f, 0.0f, 0.0f, 0.5f};
    particles[0].ids[0] = 0u;
    particles[0].ids[1] = 0u;
    particles[0].set_alive(true);
    particles[0].ids[3] = 0u;

    GpuStepPlan plan;
    plan.dt = 1.0f / 60.0f;
    sim.step(plan, make_view());

    const std::vector<GpuParticle>& result = sim.particles();
    REQUIRE(!result.empty());
    CHECK(result[0].alive());
    const EmberSdf sdf = ember_sdf_from_emitter(desc);
    CHECK(sdf.distance(result[0].position_age.xyz()) >= -1.0e-5f);
}

TEST_CASE(ember_default_sprite_path_is_unlit) {
    // Default lit_weight/emissive are zero; the mix helper must return albedo,
    // which is what the unlit fragment shader writes.
    const GpuEmitterDesc desc{};
    CHECK_NEAR(desc.lit_weight, 0.0f, 1.0e-7f);
    CHECK_NEAR(desc.emissive, 0.0f, 1.0e-7f);
    const Vec3 albedo{0.2f, 0.3f, 0.4f};
    const Vec3 value = mix_particle_shading(albedo, Vec3{9.0f, 9.0f, 9.0f}, desc.lit_weight,
                                            desc.emissive);
    CHECK_NEAR(value.x, albedo.x, 1.0e-7f);
    CHECK_NEAR(value.y, albedo.y, 1.0e-7f);
    CHECK_NEAR(value.z, albedo.z, 1.0e-7f);
}

TEST_CASE(ember_sun_direction_guard_is_finite) {
    constexpr f32 kNaN = std::numeric_limits<f32>::quiet_NaN();
    constexpr f32 kInf = std::numeric_limits<f32>::infinity();
    const auto finite_unit = [](const Vec3& value) {
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) &&
               std::fabs(length(value) - 1.0f) < 1.0e-5f;
    };
    // These are the exact values EmberPass::update() writes into GpuFrameUniforms::sun.xyz.
    for (const Vec3& invalid : {Vec3{}, Vec3{kNaN, 0.0f, 0.0f}, Vec3{0.0f, kInf, 0.0f},
                                Vec3{1.0e-9f, 0.0f, 0.0f}}) {
        const Vec3 guarded = renderer::ember_sun_direction(invalid);
        CHECK(finite_unit(guarded));
        CHECK_NEAR(guarded.y, 1.0f, 1.0e-6f);
    }
    CHECK_NEAR(renderer::ember_sun_direction({0.0f, 0.0f, 5.0f}).z, 1.0f, 1.0e-6f);
}
