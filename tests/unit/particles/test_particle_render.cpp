#include "whale/particles/ParticleRender.h"
#include "test_framework.h"
#include "unit/particles/particle_test_utils.h"

#include <cmath>
#include <vector>

using namespace whale;
using namespace whale::particles;

namespace {

EmitterAsset render_asset() {
    EmitterAsset asset = particle_test::point_emitter();
    asset.emission_rate = ScalarRange{0.0f, 0.0f};
    asset.initial_size = ScalarRange{1.0f, 1.0f};
    asset.size_over_life = ScalarCurve{1.0f};
    asset.color_over_life = ColorGradient::white();
    asset.tint = Vec4{1.0f, 1.0f, 1.0f, 1.0f};
    asset.cull_distance = 0.0f;
    asset.sort_mode = ParticleSortMode::BackToFront;
    return asset;
}

ParticleRenderContext render_context() {
    ParticleRenderContext context;
    context.view = Mat4::look_at_rh(Vec3::zero(), Vec3{0.0f, 0.0f, -1.0f}, Vec3::unit_y());
    context.view_projection = Mat4::perspective_rh_zo(radians(60.0f), 16.0f / 9.0f, 0.1f, 100.0f) *
                              context.view;
    context.camera_position = Vec3::zero();
    return context;
}

} // namespace

TEST_CASE(particle_render_billboard_geometry) {
    const EmitterAsset asset = render_asset();
    const std::vector<Particle> particles = {
        particle_test::make_particle(Vec3{0.0f, 0.0f, -5.0f}, 0.0f, 1.0f, 0u)};

    ParticleRenderContext context = render_context();
    ParticleRenderPacket packet;
    build_particle_render_data(particles, asset, context, packet);

    CHECK(packet.billboard_vertices.size() == 6u);
    CHECK(packet.mesh_instances.empty());
    REQUIRE(packet.batches.size() == 1u);
    CHECK(packet.batches[0].mode == ParticleRenderMode::Billboard);
    CHECK(packet.batches[0].count == 6u);
    CHECK(packet.batches[0].first == 0u);
    CHECK(packet.batches[0].material == asset.material);
    CHECK(packet.source_particles == 1u);
    CHECK(packet.culled_particles == 0u);
    CHECK(packet.budget_dropped == 0u);

    // Camera looks down -Z: right is +X and up is +Y. First vertex is BL.
    CHECK_NEAR(packet.billboard_vertices[0].position.x, -0.5, 1.0e-5);
    CHECK_NEAR(packet.billboard_vertices[0].position.y, -0.5, 1.0e-5);
    CHECK_NEAR(packet.billboard_vertices[0].position.z, -5.0, 1.0e-5);
    CHECK_NEAR(packet.billboard_vertices[0].uv.x, 0.0, 1.0e-6);
    CHECK_NEAR(packet.billboard_vertices[0].uv.y, 1.0, 1.0e-6);
    CHECK_NEAR(packet.billboard_vertices[1].position.x, 0.5, 1.0e-5);
    CHECK_NEAR(packet.billboard_vertices[2].position.y, 0.5, 1.0e-5);
    CHECK_NEAR(packet.billboard_vertices[5].position.x, -0.5, 1.0e-5);
    CHECK_NEAR(packet.billboard_vertices[5].position.y, 0.5, 1.0e-5);
    CHECK_NEAR(packet.billboard_vertices[0].color.x, 1.0, 1.0e-6);
    CHECK(packet.bounds.is_valid());
}

TEST_CASE(particle_render_billboard_rotation_and_colour) {
    EmitterAsset asset = render_asset();
    asset.color_over_life.keys() = {{0.0f, Vec4{1.0f, 0.0f, 0.0f, 1.0f}},
                                    {1.0f, Vec4{0.0f, 0.0f, 1.0f, 0.0f}}};
    asset.tint = Vec4{0.5f, 1.0f, 1.0f, 1.0f};

    Particle particle = particle_test::make_particle(Vec3{0.0f, 0.0f, -5.0f}, 0.5f, 1.0f, 0u);
    particle.rotation = kHalfPi;
    const std::vector<Particle> particles = {particle};

    ParticleRenderPacket packet;
    build_particle_render_data(particles, asset, render_context(), packet);

    REQUIRE(packet.billboard_vertices.size() == 6u);
    CHECK_NEAR(packet.billboard_vertices[0].position.x, 0.5, 1.0e-5);
    CHECK_NEAR(packet.billboard_vertices[0].position.y, -0.5, 1.0e-5);
    CHECK_NEAR(packet.billboard_vertices[0].color.x, 0.25, 1.0e-6);
    CHECK_NEAR(packet.billboard_vertices[0].color.y, 0.0, 1.0e-6);
    CHECK_NEAR(packet.billboard_vertices[0].color.z, 0.5, 1.0e-6);
    CHECK_NEAR(packet.billboard_vertices[0].color.w, 0.5, 1.0e-6);
}

TEST_CASE(particle_render_mesh_instances) {
    EmitterAsset asset = render_asset();
    asset.render_mode = ParticleRenderMode::Mesh;
    asset.mesh = 42u;
    asset.material = 7u;
    asset.initial_size = ScalarRange{2.0f, 2.0f};

    Particle first = particle_test::make_particle(Vec3{1.0f, 2.0f, 3.0f}, 0.0f, 1.0f, 0u);
    first.rotation = kHalfPi;
    Particle second = particle_test::make_particle(Vec3{-1.0f, 0.0f, 0.0f}, 0.0f, 1.0f, 1u);
    const std::vector<Particle> particles = {first, second};

    ParticleRenderPacket packet;
    build_particle_render_data(particles, asset, render_context(), packet);

    CHECK(packet.billboard_vertices.empty());
    CHECK(packet.mesh_instances.size() == 2u);
    REQUIRE(packet.batches.size() == 1u);
    CHECK(packet.batches[0].mode == ParticleRenderMode::Mesh);
    CHECK(packet.batches[0].mesh == 42u);
    CHECK(packet.batches[0].material == 7u);
    CHECK(packet.batches[0].count == 2u);
    CHECK(packet.batches[0].first == 0u);

    const Vec3 origin = packet.mesh_instances[0].world.transform_point(Vec3::zero());
    CHECK_NEAR(origin.x, 1.0, 1.0e-5);
    CHECK_NEAR(origin.y, 2.0, 1.0e-5);
    CHECK_NEAR(origin.z, 3.0, 1.0e-5);
    // Uniform scale is two world units; rotation is around Y.
    const Vec3 scaled = packet.mesh_instances[0].world.transform_point(Vec3{1.0f, 0.0f, 0.0f});
    CHECK_NEAR(length(scaled - origin), 2.0, 1.0e-5);
}

TEST_CASE(particle_render_sorting_modes) {
    EmitterAsset asset = render_asset();
    asset.sort_mode = ParticleSortMode::BackToFront;
    std::vector<Particle> particles = {
        particle_test::make_particle(Vec3{0.0f, 0.0f, -2.0f}, 0.0f, 1.0f, 0u),
        particle_test::make_particle(Vec3{0.0f, 0.0f, -10.0f}, 0.0f, 1.0f, 1u),
        particle_test::make_particle(Vec3{0.0f, 0.0f, -5.0f}, 0.0f, 1.0f, 2u),
    };

    ParticleRenderPacket back_to_front;
    build_particle_render_data(particles, asset, render_context(), back_to_front);
    REQUIRE(back_to_front.billboard_vertices.size() == 18u);
    CHECK_NEAR(back_to_front.billboard_vertices[0].position.z, -10.0, 1.0e-5);

    asset.sort_mode = ParticleSortMode::FrontToBack;
    ParticleRenderPacket front_to_back;
    build_particle_render_data(particles, asset, render_context(), front_to_back);
    REQUIRE(front_to_back.billboard_vertices.size() == 18u);
    CHECK_NEAR(front_to_back.billboard_vertices[0].position.z, -2.0, 1.0e-5);

    asset.sort_mode = ParticleSortMode::None;
    ParticleRenderPacket spawn_order;
    build_particle_render_data(particles, asset, render_context(), spawn_order);
    REQUIRE(spawn_order.billboard_vertices.size() == 18u);
    CHECK_NEAR(spawn_order.billboard_vertices[0].position.z, -2.0, 1.0e-5);

    // Equal distance: serial is the deterministic tie-break.
    std::vector<Particle> tied = {
        particle_test::make_particle(Vec3{0.0f, 0.0f, -5.0f}, 0.0f, 1.0f, 9u),
        particle_test::make_particle(Vec3{0.0f, 0.0f, -5.0f}, 0.0f, 1.0f, 3u),
    };
    asset.sort_mode = ParticleSortMode::BackToFront;
    ParticleRenderPacket tie_packet;
    build_particle_render_data(tied, asset, render_context(), tie_packet);
    REQUIRE(tie_packet.billboard_vertices.size() == 12u);
    // Both have identical positions; verify the serial order indirectly with
    // distinct sizes so the first six vertices belong to serial 3.
    tied[0].size_random = 0.0f; // serial 9 -> size 1
    tied[1].size_random = 1.0f; // serial 3 -> size 3
    asset.initial_size = ScalarRange{1.0f, 3.0f};
    build_particle_render_data(tied, asset, render_context(), tie_packet);
    REQUIRE(tie_packet.billboard_vertices.size() == 12u);
    CHECK_NEAR(tie_packet.billboard_vertices[0].position.x, -1.5, 1.0e-5);
}

TEST_CASE(particle_render_budget_and_distance_culling) {
    EmitterAsset asset = render_asset();
    std::vector<Particle> particles = {
        particle_test::make_particle(Vec3{0.0f, 0.0f, -2.0f}, 0.0f, 1.0f, 0u),
        particle_test::make_particle(Vec3{0.0f, 0.0f, -5.0f}, 0.0f, 1.0f, 1u),
        particle_test::make_particle(Vec3{0.0f, 0.0f, -10.0f}, 0.0f, 1.0f, 2u),
    };

    ParticleRenderContext context = render_context();
    context.budget = 2u;
    ParticleRenderPacket packet;
    build_particle_render_data(particles, asset, context, packet);
    CHECK(packet.source_particles == 3u);
    CHECK(packet.budget_dropped == 1u);
    CHECK(packet.billboard_vertices.size() == 12u);
    CHECK_NEAR(packet.billboard_vertices[0].position.z, -10.0, 1.0e-5);

    asset.cull_distance = 6.0f;
    context.budget = 0u;
    ParticleRenderPacket culled;
    build_particle_render_data(particles, asset, context, culled);
    CHECK(culled.culled_particles == 1u);
    CHECK(culled.billboard_vertices.size() == 12u);
    CHECK_NEAR(culled.billboard_vertices[0].position.z, -5.0, 1.0e-5);

    asset.cull_distance = 0.0f;
    asset.initial_size = ScalarRange{0.0f, 0.0f};
    ParticleRenderPacket invisible;
    build_particle_render_data(particles, asset, context, invisible);
    CHECK(invisible.culled_particles == 3u);
    CHECK(invisible.billboard_vertices.empty());
    CHECK(invisible.batches.empty());
}

TEST_CASE(particle_render_frustum_culling) {
    const EmitterAsset asset = render_asset();
    ParticleRenderContext context = render_context();
    context.cull_by_frustum = true;
    context.cull_by_distance = false;
    context.frustum = Frustum::from_view_projection(context.view_projection);

    std::vector<Particle> visible = {
        particle_test::make_particle(Vec3{0.0f, 0.0f, -5.0f}, 0.0f, 1.0f, 0u)};
    ParticleRenderPacket visible_packet;
    build_particle_render_data(visible, asset, context, visible_packet);
    CHECK(!visible_packet.culled_emitter);
    CHECK(visible_packet.billboard_vertices.size() == 6u);

    std::vector<Particle> behind = {
        particle_test::make_particle(Vec3{0.0f, 0.0f, 10.0f}, 0.0f, 1.0f, 0u)};
    ParticleRenderPacket behind_packet;
    build_particle_render_data(behind, asset, context, behind_packet);
    CHECK(behind_packet.culled_emitter);
    CHECK(behind_packet.culled_particles == 1u);
    CHECK(behind_packet.billboard_vertices.empty());
}

TEST_CASE(particle_render_empty_and_append) {
    const EmitterAsset asset = render_asset();
    ParticleRenderPacket empty;
    build_particle_render_data({}, asset, render_context(), empty);
    CHECK(empty.source_particles == 0u);
    CHECK(empty.billboard_vertices.empty());
    CHECK(empty.batches.empty());

    EmitterAsset first_asset = asset;
    first_asset.material = 1u;
    EmitterAsset second_asset = asset;
    second_asset.material = 2u;

    ParticleRenderPacket first;
    const std::vector<Particle> one = {
        particle_test::make_particle(Vec3{0.0f, 0.0f, -4.0f}, 0.0f, 1.0f, 0u)};
    build_particle_render_data(one, first_asset, render_context(), first);

    ParticleRenderPacket second;
    const std::vector<Particle> two = {
        particle_test::make_particle(Vec3{1.0f, 0.0f, -4.0f}, 0.0f, 1.0f, 1u),
        particle_test::make_particle(Vec3{2.0f, 0.0f, -4.0f}, 0.0f, 1.0f, 2u)};
    build_particle_render_data(two, second_asset, render_context(), second);

    ParticleRenderPacket merged;
    append_particle_render_packet(merged, std::move(first));
    append_particle_render_packet(merged, std::move(second));
    CHECK(merged.billboard_vertices.size() == 18u);
    REQUIRE(merged.batches.size() == 2u);
    CHECK(merged.batches[0].first == 0u);
    CHECK(merged.batches[0].count == 6u);
    CHECK(merged.batches[1].first == 6u);
    CHECK(merged.batches[1].count == 12u);
    CHECK(merged.source_particles == 3u);
    CHECK(merged.bounds.is_valid());
}
