// Deterministic mesh-to-SDF voxelizer and sdf-mesh collision tests. These are
// graphics-independent; the GPU probe in test_ember_sdf_mesh_gpu.cpp compares
// the same sampler against shaders/glsl/include/mesh_sdf.glsl.

#include "whale/ember/MeshSdf.h"
#include "whale/ember/GpuParticle.h"

#include "whale/asset/CookedMesh.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace whale;
using namespace whale::ember;

namespace {

asset::CookedMesh make_cube(f32 half_extent) {
    asset::CookedMesh mesh;
    mesh.vertices.resize(8u);
    const Vec3 corners[8] = {
        {-half_extent, -half_extent, -half_extent},
        {half_extent, -half_extent, -half_extent},
        {half_extent, half_extent, -half_extent},
        {-half_extent, half_extent, -half_extent},
        {-half_extent, -half_extent, half_extent},
        {half_extent, -half_extent, half_extent},
        {half_extent, half_extent, half_extent},
        {-half_extent, half_extent, half_extent},
    };
    for (usize index = 0; index < 8u; ++index) {
        mesh.vertices[index].position = corners[index];
        mesh.vertices[index].normal = normalize(corners[index]);
    }
    // Outward counter-clockwise winding, two triangles per face.
    const u32 triangles[36] = {
        0u, 2u, 1u, 0u, 3u, 2u, // -Z
        4u, 5u, 6u, 4u, 6u, 7u, // +Z
        0u, 1u, 5u, 0u, 5u, 4u, // -Y
        3u, 7u, 6u, 3u, 6u, 2u, // +Y
        0u, 4u, 7u, 0u, 7u, 3u, // -X
        1u, 2u, 6u, 1u, 6u, 5u, // +X
    };
    mesh.indices.assign(std::begin(triangles), std::end(triangles));
    mesh.bounds_min = Vec3{-half_extent, -half_extent, -half_extent};
    mesh.bounds_max = Vec3{half_extent, half_extent, half_extent};
    return mesh;
}

MeshSdfParams fast_params() {
    MeshSdfParams params;
    params.resolution = 24u;
    params.band_voxels = 3.0f;
    return params;
}

particles::EmitterAsset make_asset(const char* name, u32 capacity) {
    particles::EmitterAsset asset;
    asset.name = name;
    asset.max_particles = capacity;
    asset.emission_rate = {0.0f, 0.0f};
    asset.lifetime = {10.0f, 10.0f};
    asset.initial_size = {0.1f, 0.1f};
    asset.initial_speed = {0.0f, 0.0f};
    asset.gravity = Vec3{0.0f, 0.0f, 0.0f};
    asset.duration = 0.0f;
    return asset;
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

TEST_CASE(mesh_sdf_voxelizer_is_deterministic_and_hashed) {
    const asset::CookedMesh mesh = make_cube(0.5f);
    const MeshSdfVolume first = build_mesh_sdf(mesh, fast_params());
    MeshSdfStatus status = MeshSdfStatus::EmptyMesh;
    const MeshSdfVolume second = build_mesh_sdf(mesh, fast_params(), &status);

    CHECK(status == MeshSdfStatus::Ok);
    REQUIRE(first.valid());
    CHECK(second.valid());
    CHECK(first.content_hash == second.content_hash);
    CHECK(first.data.size() == second.data.size());
    CHECK(std::equal(first.data.begin(), first.data.end(), second.data.begin()));
    CHECK(first.dims[0] == 24u);
    CHECK(first.voxel_count() == 24u * 24u * 24u);
    CHECK(first.max_distance > 0.0f);
    CHECK(first.bounds_min.x < -0.5f);
    CHECK(first.bounds_max.x > 0.5f);
}

TEST_CASE(mesh_sdf_cube_sign_is_correct) {
    MeshSdfParams params = fast_params();
    params.resolution = 32u;
    const MeshSdfVolume volume = build_mesh_sdf(make_cube(0.5f), params);
    REQUIRE(volume.valid());

    // Winding parity: the centre is inside, the exterior is outside, and a
    // point just inside the +X face has the exact negative distance.
    CHECK(volume.sample_local(Vec3{0.0f, 0.0f, 0.0f}) < 0.0f);
    CHECK(volume.sample_local(Vec3{1.0f, 0.0f, 0.0f}) > 0.0f);
    const f32 inside_face = volume.sample_local(Vec3{0.35f, 0.0f, 0.0f});
    CHECK(inside_face < -0.05f);
    CHECK(inside_face > -0.22f);

    // A far interior point stays negative even when its distance is clamped.
    CHECK(volume.sample_local(Vec3{0.0f, 0.0f, 0.0f}) <= -0.05f);
    // Outside the padded bounds is always outside.
    CHECK(volume.sample_local(Vec3{2.0f, 0.0f, 0.0f}) > 0.0f);
}

TEST_CASE(mesh_sdf_gradient_points_out_and_push_converges) {
    MeshSdfParams params = fast_params();
    params.resolution = 32u;
    const MeshSdfVolume volume = build_mesh_sdf(make_cube(0.5f), params);
    REQUIRE(volume.valid());

    const Vec3 point{0.40f, 0.0f, 0.0f};
    const Vec3 gradient = volume.gradient_local(point);
    CHECK(gradient.x > 0.0f);
    CHECK(std::fabs(gradient.x) > std::fabs(gradient.y));
    CHECK(std::fabs(gradient.x) > std::fabs(gradient.z));

    MeshSdfPush push = mesh_sdf_push_out(volume, Mat4::identity(), point,
                                         Vec3{-1.0f, 0.0f, 0.0f}, 0.5f, 0.2f);
    REQUIRE(push.hit);
    CHECK(push.position.x > 0.49f);
    CHECK(push.velocity.x > 0.0f);
    // Tangent is damped by 1 - friction, normal is reflected with restitution.
    CHECK_NEAR(push.velocity.y, 0.0f, 1.0e-6f);
    CHECK_NEAR(push.velocity.z, 0.0f, 1.0e-6f);

    Vec3 position = push.position;
    Vec3 velocity = push.velocity;
    for (u32 iteration = 0; iteration < 4u; ++iteration) {
        const MeshSdfPush next =
            mesh_sdf_push_out(volume, Mat4::identity(), position, velocity, 0.5f, 0.2f);
        if (!next.hit) {
            break;
        }
        position = next.position;
        velocity = next.velocity;
    }
    CHECK(volume.sample_local(position) >= -2.0e-2f);
}

TEST_CASE(mesh_sdf_ignores_degenerate_triangles) {
    const asset::CookedMesh base = make_cube(0.5f);
    const MeshSdfVolume reference = build_mesh_sdf(base, fast_params());
    REQUIRE(reference.valid());

    asset::CookedMesh with_degenerate = base;
    with_degenerate.indices.push_back(0u);
    with_degenerate.indices.push_back(0u);
    with_degenerate.indices.push_back(1u);
    with_degenerate.indices.push_back(2u);
    with_degenerate.indices.push_back(2u);
    with_degenerate.indices.push_back(2u);
    const MeshSdfVolume filtered = build_mesh_sdf(with_degenerate, fast_params());
    REQUIRE(filtered.valid());
    // A zero-area triangle contributes no distance and no winding, so the
    // volume is byte-identical to the source without it.
    CHECK(filtered.content_hash == reference.content_hash);
    CHECK(filtered.sample_local(Vec3{0.0f, 0.0f, 0.0f}) < 0.0f);
}

TEST_CASE(mesh_sdf_empty_mesh_falls_back) {
    asset::CookedMesh empty;
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfVolume volume = build_mesh_sdf(empty, fast_params(), &status);
    CHECK(status == MeshSdfStatus::EmptyMesh);
    CHECK(!volume.valid());
    CHECK(volume.data.empty());
    // An invalid volume samples as a positive clamp and never reports a hit.
    CHECK(volume.sample_local(Vec3{0.0f, 0.0f, 0.0f}) >= 0.0f);
    CHECK(!mesh_sdf_push_out(volume, Mat4::identity(), Vec3{0.0f, 0.0f, 0.0f},
                             Vec3{0.0f, 0.0f, 0.0f}, 1.0f, 0.0f)
               .hit);
}

TEST_CASE(mesh_sdf_memory_cap_rejects_before_allocation) {
    MeshSdfParams params;
    params.resolution = 64u;
    params.max_voxels = 1024u;
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfVolume volume = build_mesh_sdf(make_cube(0.5f), params, &status);
    CHECK(status == MeshSdfStatus::TooManyVoxels);
    CHECK(!volume.valid());
    CHECK(volume.data.empty());
}

TEST_CASE(mesh_sdf_rejects_non_finite_input) {
    asset::CookedMesh mesh = make_cube(0.5f);
    mesh.vertices[0].position.x = std::nanf("");
    MeshSdfStatus status = MeshSdfStatus::Ok;
    const MeshSdfVolume volume = build_mesh_sdf(mesh, fast_params(), &status);
    CHECK(status == MeshSdfStatus::NonFiniteInput);
    CHECK(!volume.valid());

    // A non-finite query point also returns the positive clamp without NaN.
    const MeshSdfVolume valid = build_mesh_sdf(make_cube(0.5f), fast_params());
    REQUIRE(valid.valid());
    const f32 sampled = valid.sample_local(Vec3{std::nanf(""), 0.0f, 0.0f});
    CHECK(std::isfinite(sampled));
    CHECK(sampled >= 0.0f);
}

TEST_CASE(mesh_sdf_cpu_push_out_keeps_particles_outside) {
    const MeshSdfVolume volume = build_mesh_sdf(make_cube(0.5f), fast_params());
    REQUIRE(volume.valid());

    particles::EmitterAsset asset = make_asset("mesh", 8u);
    GpuEmitterDesc desc = bake_emitter_desc(asset, Mat4::identity(), 3u, 0u, 0u, 8u, true);
    desc.collision_mode = static_cast<u32>(CollisionMode::SdfMesh);
    desc.restitution = 0.4f;
    desc.friction = 0.1f;

    GpuParticleSim sim;
    const GpuEmitterDesc descs[] = {desc};
    sim.configure(descs);
    sim.set_sdf_volume(0u, &volume);

    GpuParticle& particle = sim.mutable_particles()[0];
    particle.position_age = Vec4{0.2f, 0.1f, 0.0f, 0.0f};
    particle.velocity_life = Vec4{2.0f, 0.0f, 0.0f, 10.0f};
    particle.ids[0] = 0u;
    particle.ids[1] = 0u;
    particle.set_alive(true);

    GpuStepPlan plan;
    plan.dt = 1.0f / 60.0f;
    for (u32 step = 0; step < 8u; ++step) {
        sim.step(plan, make_view());
    }
    REQUIRE(sim.stats().alive == 1u);
    const Vec3 position = sim.particles()[0].position_age.xyz();
    CHECK(volume.sample_local(position) >= -2.0e-2f);
    CHECK(std::isfinite(position.x));
    CHECK(std::isfinite(position.y));
    CHECK(std::isfinite(position.z));
}

TEST_CASE(mesh_sdf_replay_is_bitwise_identical) {
    const MeshSdfVolume volume = build_mesh_sdf(make_cube(0.5f), fast_params());
    REQUIRE(volume.valid());

    particles::EmitterAsset asset = make_asset("mesh-replay", 32u);
    asset.emission_rate = {120.0f, 120.0f};
    asset.shape = particles::EmissionShape::Cone;
    asset.cone_angle_deg = 35.0f;
    asset.lifetime = {0.75f, 2.0f};
    asset.initial_speed = {1.0f, 5.0f};
    asset.gravity = Vec3{0.0f, -9.81f, 0.0f};
    GpuEmitterDesc desc = bake_emitter_desc(asset, Mat4::identity(), 7u, 0u, 0u, 32u, true);
    desc.collision_mode = static_cast<u32>(CollisionMode::SdfMesh);
    desc.restitution = 0.4f;
    desc.friction = 0.2f;

    GpuParticleSim a;
    GpuParticleSim b;
    const GpuEmitterDesc descs[] = {desc};
    a.configure(descs);
    b.configure(descs);
    a.set_sdf_volume(0u, &volume);
    b.set_sdf_volume(0u, &volume);
    for (u32 step = 0; step < 40u; ++step) {
        a.advance(1.0f / 60.0f, make_view());
        b.advance(1.0f / 60.0f, make_view());
    }
    REQUIRE(a.stats().alive == b.stats().alive);
    REQUIRE(a.stats().alive > 0u);
    for (u32 index = 0; index < a.stats().alive; ++index) {
        const u32 slot_a = a.alive_indices()[index];
        const u32 slot_b = b.alive_indices()[index];
        CHECK(slot_a == slot_b);
        CHECK(a.particles()[slot_a].position_age.x == b.particles()[slot_b].position_age.x);
        CHECK(a.particles()[slot_a].position_age.y == b.particles()[slot_b].position_age.y);
        CHECK(a.particles()[slot_a].position_age.z == b.particles()[slot_b].position_age.z);
        CHECK(a.particles()[slot_a].velocity_life.x == b.particles()[slot_b].velocity_life.x);
        CHECK(a.particles()[slot_a].velocity_life.y == b.particles()[slot_b].velocity_life.y);
        CHECK(a.particles()[slot_a].velocity_life.z == b.particles()[slot_b].velocity_life.z);
    }
}

TEST_CASE(mesh_sdf_mode_names_are_stable) {
    CHECK(std::string(collision_mode_name(CollisionMode::SdfMesh)) == "sdf-mesh");
    CHECK(static_cast<u32>(CollisionMode::SdfMesh) == 7u);
    CHECK(std::string(mesh_sdf_status_name(MeshSdfStatus::Ok)) == "ok");
}
