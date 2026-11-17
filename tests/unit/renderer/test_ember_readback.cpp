// Debug readback of the GPU particle state buffer. The CPU reference exists,
// but a whole emitter's positions/life had no device-side capture before v2.

#include "gpu_test_context.h"
#include "test_framework.h"
#include "test_paths.h"
#include "whale/renderer/ember/Ember.h"

#include <array>
#include <cmath>
#include <string>
#include <vector>

using namespace whale;

TEST_CASE(gpu_ember_particle_state_readback) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_ember_particle_state_readback");
        return;
    }
#ifndef WHALE_R0_SHADER_DIR
    test::report_skip("gpu_ember_particle_state_readback", "no shader directory");
    return;
#else
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute) {
        test::report_skip("gpu_ember_particle_state_readback", "compute unsupported");
        return;
    }
    renderer::EmberPass pass;
    std::string error;
    REQUIRE(pass.create(device, test::absolute_path(WHALE_R0_SHADER_DIR), &error));
    if (!pass.gpu_path()) {
        test::report_skip("gpu_ember_particle_state_readback", "GPU emitter path unavailable");
        return;
    }
    renderer::EmberInstance instance;
    instance.sort_mode = 2u;
    instance.flags = 3u;
    const std::array<renderer::EmberInstance, 1> emitters = {instance};
    REQUIRE(pass.set_emitters(device, emitters, &error));
    ember::GpuEmitterDesc baked{};
    REQUIRE(pass.debug_read_emitter_desc(0u, baked));
    CHECK(baked.sort_mode == 2u);
    CHECK(baked.flags == 3u);

    ember::GpuFrameView view;
    view.view = Mat4::identity();
    view.projection = Mat4::perspective_rh_zo(1.0471976f, 1.0f, 0.1f, 100.0f);
    view.camera_position = Vec3{0.0f, 0.0f, 5.0f};
    REQUIRE(pass.debug_step(device, 1.0f / 60.0f, view, Vec3{0.0f, 1.0f, 0.0f}, 1.0f, 1.0f));

    std::vector<ember::GpuParticle> particles;
    REQUIRE(pass.debug_readback_particles(device, particles, &error));
    CHECK(error.empty());
    CHECK(particles.size() == pass.slot_count());
    bool finite = true;
    for (const ember::GpuParticle& particle : particles) {
        if (!std::isfinite(particle.position_age.x) || !std::isfinite(particle.position_age.y) ||
            !std::isfinite(particle.position_age.z)) {
            finite = false;
        }
    }
    CHECK(finite);
#endif
}

TEST_CASE(gpu_ember_opaque_sprite_permutation_is_opt_in) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_ember_opaque_sprite_permutation_is_opt_in");
        return;
    }
    rhi::Device& device = gpu.device();
    const std::filesystem::path shaders = test::absolute_path(WHALE_R0_SHADER_DIR);

    renderer::EmberPass blended;
    std::string error;
    REQUIRE(blended.create(device, shaders, &error));
    CHECK(blended.valid());
    CHECK(!blended.opaque_sprite_pipeline_ready());

    renderer::EmberSettings settings;
    settings.opaque_sprites = true;
    renderer::EmberPass opaque;
    opaque.set_settings(settings);
    REQUIRE(opaque.create(device, shaders, &error));
    CHECK(opaque.valid());
    CHECK(opaque.opaque_sprite_pipeline_ready());
    CHECK(opaque.settings().opaque_sprites);
}

TEST_CASE(gpu_ember_near_plane_ccd_matches_cpu_reference) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("gpu_ember_near_plane_ccd_matches_cpu_reference");
        return;
    }
#ifndef WHALE_R0_SHADER_DIR
    test::report_skip("gpu_ember_near_plane_ccd_matches_cpu_reference", "no shader directory");
    return;
#else
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute) {
        test::report_skip("gpu_ember_near_plane_ccd_matches_cpu_reference", "compute unsupported");
        return;
    }
    renderer::EmberPass pass;
    std::string error;
    REQUIRE(pass.create(device, test::absolute_path(WHALE_R0_SHADER_DIR), &error));
    if (!pass.gpu_path()) {
        test::report_skip("gpu_ember_near_plane_ccd_matches_cpu_reference", "GPU path unavailable");
        return;
    }
    renderer::EmberInstance instance;
    instance.asset.emission_rate = {0.0f, 0.0f};
    const std::array<renderer::EmberInstance, 1> emitters = {instance};
    REQUIRE(pass.set_emitters(device, emitters, &error));

    ember::GpuFrameView view;
    view.view = Mat4::identity();
    view.projection = Mat4::perspective_rh_zo(1.0471976f, 1.0f, 0.1f, 100.0f);
    view.camera_position = Vec3{0.0f, 0.0f, 5.0f};
    // The first update consumes the emitter upload so the seed is not overwritten.
    REQUIRE(pass.debug_step(device, 1.0f / 60.0f, view, Vec3{0.0f, 1.0f, 0.0f}, 1.0f, 1.0f));

    std::array<ember::GpuParticle, 1> seeded{};
    seeded[0].position_age = Vec4{0.0f, 0.0f, -0.2f, 0.0f};
    seeded[0].velocity_life = Vec4{0.0f, 0.0f, 20.0f, 10.0f};
    seeded[0].ids[0] = 0u;
    seeded[0].ids[1] = 0u;
    seeded[0].set_alive(true);
    REQUIRE(pass.debug_seed_particles(device, seeded, &error));

    REQUIRE(pass.debug_step(device, 1.0f / 60.0f, view, Vec3{0.0f, 1.0f, 0.0f}, 1.0f, 1.0f));
    std::vector<ember::GpuParticle> result;
    REQUIRE(pass.debug_readback_particles(device, result, &error));
    REQUIRE(result.size() == pass.slot_count());
    CHECK(result[0u].alive());
    CHECK_NEAR(result[0u].position_age.z, -view.near_plane, 2.0e-3f);

    // A particle already behind the camera is killed by the GPU shader; the
    // counter must reach EmberFrameStats through the counter buffer.
    std::array<ember::GpuParticle, 1> doomed{};
    doomed[0].position_age = Vec4{0.0f, 0.0f, 1.0f, 0.0f};
    doomed[0].velocity_life = Vec4{0.0f, 0.0f, 0.0f, 10.0f};
    doomed[0].ids[0] = 0u;
    doomed[0].ids[1] = 0u;
    doomed[0].set_alive(true);
    REQUIRE(pass.debug_seed_particles(device, doomed, &error));
    REQUIRE(pass.debug_step(device, 1.0f / 60.0f, view, Vec3{0.0f, 1.0f, 0.0f}, 1.0f, 1.0f));
    // Counters are read at the start of the following update (one-frame lag).
    REQUIRE(pass.debug_step(device, 1.0f / 60.0f, view, Vec3{0.0f, 1.0f, 0.0f}, 1.0f, 1.0f));
    u32 gpu_killed = 0u;
    u32 gpu_dropped = 0u;
    REQUIRE(pass.debug_read_counters(device, gpu_killed, gpu_dropped));
    CHECK(gpu_killed >= 1u);
#endif
}
