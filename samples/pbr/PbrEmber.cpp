#include "PbrEmber.h"

#include "whale/core/Log.h"
#include "whale/math/Mat4.h"

#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace whale::pbr_sample {

bool setup_ember_particles(rhi::Device& device, const std::filesystem::path& shader_directory,
                           const Options& options, renderer::EmberPass& pass, ember::MeshSdfVolume& sdf_demo,
                           bool& sdf_ready) {
    if (!options.ember) {
        return pass.valid();
    }
    std::string particle_error;
    if (!pass.create(device, shader_directory, &particle_error)) {
        WHALE_LOG_WARN("app", "GPU particles disabled: {}", particle_error);
        return false;
    }

    const auto make_curve = [](std::initializer_list<std::pair<f32, f32>> keys) {
        whale::particles::ScalarCurve curve;
        curve.keys().clear();
        for (const auto& [time, value] : keys) {
            curve.keys().push_back(whale::particles::ScalarCurveKey{time, value, 0.0f, 0.0f});
        }
        curve.normalize();
        return curve;
    };
    const auto make_gradient = [](std::initializer_list<std::pair<f32, whale::Vec4>> keys) {
        whale::particles::ColorGradient gradient;
        gradient.keys().clear();
        for (const auto& [time, color] : keys) {
            gradient.keys().push_back(whale::particles::ColorKey{time, color});
        }
        gradient.normalize();
        return gradient;
    };

    if (options.ember_sdf_mesh) {
        // A 0.9 m closed cube at the emitter origin. Resolution 32 keeps
        // startup fast; the production default is 64 and the cap is 64^3.
        const whale::f32 h = 0.45f;
        const whale::Vec3 corners[8] = {
            {-h, -h, -h}, {h, -h, -h}, {h, h, -h}, {-h, h, -h},
            {-h, -h, h},  {h, -h, h},  {h, h, h},  {-h, h, h},
        };
        const whale::u32 triangles[36] = {
            0u, 2u, 1u, 0u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u, 0u, 1u, 5u, 0u, 5u, 4u,
            3u, 7u, 6u, 3u, 6u, 2u, 0u, 4u, 7u, 0u, 7u, 3u, 1u, 2u, 6u, 1u, 6u, 5u,
        };
        whale::ember::MeshSdfParams params;
        params.resolution = 32u;
        params.band_voxels = 3.0f;
        whale::ember::MeshSdfStatus status = whale::ember::MeshSdfStatus::Ok;
        sdf_demo = whale::ember::build_mesh_sdf(corners, triangles, params, &status);
        sdf_ready = sdf_demo.valid();
        WHALE_LOG_INFO("app", "mesh SDF demo: {} ({}, {}^3, hash {:016x})",
                       whale::ember::mesh_sdf_status_name(status), sdf_ready ? "valid" : "fallback",
                       params.resolution, sdf_demo.content_hash);
    }

    whale::particles::EmitterAsset sparks;
    sparks.name = "demo_sparks";
    sparks.max_particles = 100000u;
    sparks.emission_rate = {90000.0f, 90000.0f};
    sparks.lifetime = {0.65f, 1.25f};
    sparks.initial_speed = {1.6f, 4.8f};
    sparks.initial_size = {0.018f, 0.045f};
    sparks.rotation = {0.0f, 6.283f};
    sparks.angular_velocity = {-2.0f, 2.0f};
    sparks.gravity = {0.0f, -4.2f, 0.0f};
    sparks.drag = 0.35f;
    sparks.shape = whale::particles::EmissionShape::Cone;
    sparks.direction = {0.0f, 1.0f, 0.0f};
    sparks.cone_angle_deg = 32.0f;
    sparks.spread_deg = 14.0f;
    sparks.size_over_life = make_curve({{0.0f, 1.0f}, {0.55f, 0.6f}, {1.0f, 0.05f}});
    sparks.color_over_life = make_gradient({{0.0f, {1.0f, 0.95f, 0.75f, 1.0f}},
                                            {0.35f, {1.0f, 0.55f, 0.16f, 0.9f}},
                                            {1.0f, {0.55f, 0.08f, 0.02f, 0.0f}}});
    sparks.tint = {3.2f, 1.7f, 0.7f, 1.0f};
    sparks.sort_mode = whale::particles::ParticleSortMode::BackToFront;
    sparks.cull_distance = 90.0f;
    sparks.random_seed = 0x5EED5EEDull;

    whale::particles::EmitterAsset ribbons;
    ribbons.name = "demo_ribbons";
    ribbons.max_particles = 20000u;
    ribbons.emission_rate = {18000.0f, 18000.0f};
    ribbons.lifetime = {0.8f, 1.5f};
    ribbons.initial_speed = {1.2f, 3.2f};
    ribbons.initial_size = {0.04f, 0.08f};
    ribbons.gravity = {0.0f, 0.35f, 0.0f};
    ribbons.drag = 0.7f;
    ribbons.shape = whale::particles::EmissionShape::Sphere;
    ribbons.shape_radius = 0.55f;
    ribbons.direction = {0.0f, 1.0f, 0.0f};
    ribbons.size_over_life = make_curve({{0.0f, 1.0f}, {1.0f, 0.2f}});
    ribbons.color_over_life =
        make_gradient({{0.0f, {0.55f, 0.9f, 1.4f, 0.9f}}, {1.0f, {0.1f, 0.35f, 0.9f, 0.0f}}});
    ribbons.tint = {0.5f, 1.0f, 1.8f, 1.0f};
    ribbons.sort_mode = whale::particles::ParticleSortMode::BackToFront;
    ribbons.cull_distance = 90.0f;
    ribbons.random_seed = 0x1BB0ull;

    whale::particles::EmitterAsset smoke;
    smoke.name = "demo_smoke";
    smoke.max_particles = 8000u;
    smoke.emission_rate = {3800.0f, 3800.0f};
    smoke.lifetime = {2.2f, 4.0f};
    smoke.initial_speed = {0.35f, 1.1f};
    smoke.initial_size = {0.45f, 1.15f};
    smoke.gravity = {0.0f, 0.22f, 0.0f};
    smoke.drag = 0.55f;
    smoke.shape = whale::particles::EmissionShape::Sphere;
    smoke.shape_radius = 0.85f;
    smoke.direction = {0.0f, 1.0f, 0.0f};
    smoke.size_over_life = make_curve({{0.0f, 0.45f}, {1.0f, 1.5f}});
    smoke.color_over_life = make_gradient({{0.0f, {0.55f, 0.58f, 0.62f, 0.10f}},
                                           {0.5f, {0.42f, 0.45f, 0.5f, 0.09f}},
                                           {1.0f, {0.3f, 0.32f, 0.36f, 0.0f}}});
    smoke.tint = {0.9f, 0.95f, 1.05f, 1.0f};
    smoke.sort_mode = whale::particles::ParticleSortMode::BackToFront;
    smoke.cull_distance = 70.0f;
    smoke.random_seed = 0x5A0CEull;

    whale::particles::EmitterAsset lights;
    lights.name = "demo_lights";
    lights.max_particles = 512u;
    lights.emission_rate = {260.0f, 260.0f};
    lights.lifetime = {0.6f, 1.4f};
    lights.initial_speed = {0.4f, 1.4f};
    lights.initial_size = {0.06f, 0.12f};
    lights.gravity = {0.0f, 0.4f, 0.0f};
    lights.drag = 0.8f;
    lights.shape = whale::particles::EmissionShape::Sphere;
    lights.shape_radius = 0.8f;
    lights.color_over_life =
        make_gradient({{0.0f, {1.0f, 0.75f, 0.35f, 1.0f}}, {1.0f, {0.6f, 0.2f, 0.05f, 0.0f}}});
    lights.tint = {4.0f, 2.0f, 0.9f, 1.0f};
    lights.random_seed = 0x116417ull;

    std::vector<renderer::EmberInstance> instances;
    renderer::EmberInstance spark_instance;
    spark_instance.asset = sparks;
    spark_instance.transform = Mat4::translation({0.0f, 0.15f, 0.0f});
    spark_instance.seed = 11;
    spark_instance.render_kind = whale::ember::RenderKind::Sprite;
    spark_instance.collision = whale::ember::CollisionMode::PlaneBounce;
    spark_instance.plane_y = 0.0f;
    spark_instance.restitution = 0.35f;
    spark_instance.friction = 0.45f;
    if (options.ember_sdf_mesh && sdf_ready) {
        spark_instance.collision = whale::ember::CollisionMode::SdfMesh;
        spark_instance.sdf_mesh = &sdf_demo;
        spark_instance.transform = Mat4::translation({0.0f, 1.35f, 0.0f});
    }
    spark_instance.soft_distance = 0.25f;
    spark_instance.lit_weight = 0.65f;
    spark_instance.emissive = 0.75f;
    instances.push_back(spark_instance);

    renderer::EmberInstance ribbon_instance;
    ribbon_instance.asset = ribbons;
    ribbon_instance.transform = Mat4::translation({-2.4f, 1.2f, 0.6f});
    ribbon_instance.seed = 23;
    ribbon_instance.render_kind = whale::ember::RenderKind::Ribbon;
    ribbon_instance.trail_width = 0.018f;
    ribbon_instance.soft_distance = 0.3f;
    instances.push_back(ribbon_instance);

    renderer::EmberInstance smoke_instance;
    smoke_instance.asset = smoke;
    smoke_instance.transform = Mat4::translation({2.1f, 1.0f, 0.8f});
    smoke_instance.seed = 37;
    smoke_instance.render_kind = whale::ember::RenderKind::Sprite;
    smoke_instance.soft_distance = 1.1f;
    smoke_instance.lit_weight = 1.0f;
    smoke_instance.emissive = 0.05f;
    instances.push_back(smoke_instance);

    renderer::EmberInstance light_instance;
    light_instance.asset = lights;
    light_instance.transform = Mat4::translation({0.0f, 2.3f, 0.0f});
    light_instance.seed = 41;
    light_instance.render_kind = whale::ember::RenderKind::Light;
    light_instance.light_budget = 64;
    light_instance.light_intensity = 2.2f;
    light_instance.soft_distance = 0.4f;
    instances.push_back(light_instance);

    if (!pass.set_emitters(device, instances, &particle_error)) {
        WHALE_LOG_WARN("app", "GPU particles disabled: {}", particle_error);
        pass.destroy();
        return false;
    }
    renderer::EmberSettings particle_settings;
    particle_settings.enabled = true;
    particle_settings.debug_view = options.ember_shadow_debug ? 3u : options.ember_debug ? 1u : 0u;
    particle_settings.light_budget = options.ember_light_budget;
    particle_settings.lighting = options.ember_lit;
    pass.set_settings(particle_settings);
    WHALE_LOG_INFO("app", "GPU particles: {} slots, {} emitters, {} path", pass.slot_count(),
                   instances.size(), pass.gpu_path() ? "compute" : "CPU fallback");
    return true;
}

ember::GpuFrameView ember_frame_view(const renderer::Camera& camera, const Mat4& projection) {
    ember::GpuFrameView view;
    view.view = camera.view();
    view.projection = projection;
    view.camera_position = camera.position();
    view.near_plane = camera.near_plane();
    view.far_plane = camera.far_plane();
    return view;
}

void update_ember_frame(rhi::Device& device, const renderer::Camera& camera, const Mat4& projection,
                        const EmberFrameInputs& inputs, renderer::EmberPass& pass) {
    const ember::GpuFrameView view = ember_frame_view(camera, projection);
    renderer::EmberSettings settings = pass.settings();
    // `--ember-debug` shows the sprite/ribbon breakdown, `--ember-shadow-debug` the shadow probe view;
    // the shadow view wins when both are set because it is the more specific one.
    settings.debug_view = inputs.options.ember_shadow_debug ? 3u : inputs.options.ember_debug ? 1u : 0u;
    settings.light_budget = inputs.options.ember_light_budget;
    settings.lighting = inputs.options.ember_lit;
    pass.set_settings(settings);

    renderer::EmberLightingResources lighting;
    lighting.ibl = inputs.ibl;
    lighting.shadow = inputs.lighting_shadow;
    lighting.umbra = inputs.umbra;
    lighting.shadows = inputs.shadows_enabled;
    lighting.ibl_enabled = inputs.ibl_enabled;
    pass.set_lighting(lighting);

    pass.update(device, inputs.delta_time, view, inputs.sun_direction, inputs.sun_intensity, inputs.exposure,
                inputs.sun_color);
}

void log_ember_stats(const renderer::Camera& camera, const Mat4& projection, renderer::EmberPass& pass,
                     u32 rendered_frames) {
    const renderer::EmberFrameStats stats = pass.stats(ember_frame_view(camera, projection));
    WHALE_LOG_INFO("particles",
                   "frame {}: alive {} / {} slots, sprite {} mesh {} ribbon {} light {}, "
                   "spawned {}, sort {} stages / {} pairs, dispatches {}, overdraw {:.2f}, "
                   "sdf {} volumes / {} voxels / {} B, path {}",
                   rendered_frames, stats.alive, stats.slots, stats.sprite_draws, stats.mesh_draws,
                   stats.ribbon_draws, stats.light_draws, stats.spawned, stats.sort_stages,
                   stats.sort_capacity, stats.dispatch_count, stats.overdraw, stats.sdf_volumes,
                   stats.sdf_voxels, stats.sdf_bytes, stats.gpu_path ? "compute" : "cpu");
}

} // namespace whale::pbr_sample
