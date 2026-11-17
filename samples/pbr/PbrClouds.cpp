#include "PbrClouds.h"

#include "whale/core/Log.h"
#include "whale/math/Math.h"
#include "whale/renderer/CloudDistantSkyLight.h"
#include "whale/renderer/CloudLocalLights.h"

#include <algorithm>
#include <cmath>

namespace whale::pbr_sample {

bool setup_clouds(rhi::Device& device, const std::filesystem::path& shader_directory,
                  const Options& options, const renderer::CloudNoiseVolume& noise, u32 width,
                  u32 height, CloudSetup& state) {
    state.layer.planet_radius_km = 6360.0f;
    state.layer.bottom_altitude_km = options.cloud_bottom_km;
    state.layer.layer_height_km = options.cloud_height_km;
    state.layer.coverage = options.cloud_coverage;
    state.layer.density = options.cloud_density;
    state.layer.tracing_max_m = options.cloud_distance_m;
    state.layer.wind = Vec2{options.cloud_wind_x, options.cloud_wind_z};
    state.noise_params = noise.valid() ? noise.params() : renderer::CloudNoiseParams{};

    if (!options.clouds) {
        return true;
    }

    std::string error;
    if (!state.pass.create(device, shader_directory, width, height, &error)) {
        WHALE_LOG_WARN("app", "volumetric clouds disabled: {}", error);
        return true;
    }
    if (noise.valid()) {
 // Same volume the shadow trace binds; without it the pass keeps its own white fallback.
        state.pass.set_noise_texture(device, *noise.texture(), *noise.sampler());
    }
    WHALE_LOG_INFO("app",
                 "volumetric clouds enabled: layer {:.1f}-{:.1f} km, coverage {:.2f}, "
                 "density {:.4f}/m, trace {}x{}, noise {}",
                 options.cloud_bottom_km, options.cloud_bottom_km + options.cloud_height_km,
                 options.cloud_coverage, options.cloud_density, state.pass.trace_width(),
                 state.pass.trace_height(),
                 state.noise_params.enabled ? "texture flipbook" : "procedural fBm");
    return true;
}

renderer::CloudFrameParams make_cloud_frame(const renderer::Camera& camera,
                                            const renderer::SunLighting& sun,
                                            const Options& options, const CloudSetup& state,
                                            f32 time, f32 aspect,
                                            std::span<const GpuLight> scene_lights) {
    renderer::CloudFrameParams frame;
    frame.camera_position = camera.position();
    const f32 tan_half_fov = std::tan(radians(camera.field_of_view_y_degrees()) * 0.5f);
    frame.camera_forward = camera.forward();
    frame.camera_right = camera.right() * (tan_half_fov * aspect);
    frame.camera_up = camera.up() * tan_half_fov;
    frame.near_plane = camera.near_plane();
    frame.far_plane = camera.far_plane();
    frame.sun = sun;
    frame.layer = state.layer;
 // Options are live: quality/preset code may change them without recreating the pass.
    frame.layer.bottom_altitude_km = options.cloud_bottom_km;
    frame.layer.layer_height_km = options.cloud_height_km;
    frame.layer.coverage = options.cloud_coverage;
    frame.layer.density = options.cloud_density;
    frame.layer.tracing_max_m = options.cloud_distance_m;
    frame.layer.wind = Vec2{options.cloud_wind_x, options.cloud_wind_z};
    frame.noise = state.noise_params;
    frame.time = time;
 // VolumetricCloud.usf:620-624 and 869-877: the opt-in per-sample atmosphere
 // transmittance permutation, resolved from the live options every frame.
    frame.per_sample_transmittance = options.cloud_per_sample_transmittance;
    frame.atmosphere_bottom_radius_km = 6360.0f;
    frame.atmosphere_top_radius_km = 6420.0f;
    frame.outer_illuminance = sun.outer_illuminance;
 // CLOUD_SAMPLE_SECOND_LIGHT (VolumetricCloud.usf:626-644): the second
 // atmosphere light state. The direction uses the same Y-up convention as the
 // sun (TimeOfDay), and the on-ground colour is the atmosphere transmittance
 // along that direction - the reference derives it from the same atmosphere.
    frame.light1.present = options.cloud_second_light;
    {
        const f32 elevation = radians(options.second_light_elevation_degrees);
        const f32 azimuth = radians(options.second_light_azimuth_degrees);
        frame.light1.direction =
            normalize(Vec3{std::sin(azimuth) * std::cos(elevation), std::sin(elevation),
                           -std::cos(azimuth) * std::cos(elevation)});
    }
    frame.light1.outer_illuminance = options.second_light_illuminance;
    frame.light1.cloud_scattered_luminance_scale = Vec3{options.second_light_scale};
 // The on-ground post-transmittance pair: the atmosphere colour at ground level
 // along light1 times the outer illuminance, mirroring what the reference's renderer
 // precomputes as AtmosphereLightIlluminanceOnGroundPostTransmittance[1].
    frame.light1.color = renderer::transmittance_to_top(
        0.002f, frame.light1.direction.y, renderer::AtmosphereParams{}, 32);
    frame.light1.illuminance = options.second_light_illuminance;
 // CLOUD_SAMPLE_LOCAL_LIGHTS (VolumetricCloud.usf:1188-1298): the scene's
 // point lights, opt-in. the reference's `LocalLightsShadowSampleCount` cvar has no
 // pinned default in this reference tree, so the sample exposes it directly.
    if (options.cloud_local_lights) {
        static thread_local std::vector<renderer::CloudLocalLight> converted;
        make_cloud_local_lights(scene_lights, std::clamp(options.cloud_local_lights_max, 1u, 4u),
                                converted);
        frame.local_lights = std::span<const renderer::CloudLocalLight>{converted.data(),
                                                                       converted.size()};
        frame.local_lights_shadow_sample_count = options.cloud_local_lights_shadow_samples;
    }
 // the reference's distant sky light luminance (VolumetricCloud.usf:693-714, 891-900):
 // the host integrates the 64-direction sphere at the sample altitude with the
 // sun's outer-space illuminance. The project's multi-scattering ambient scale
 // (`multi.y`) stays as the SkyLight-intensity analogue.
    if (options.cloud_distant_sky_light) {
        renderer::CloudDistantSkyLightParams distant;
        distant.enabled = true;
        distant.sample_altitude_km = options.cloud_distant_sky_light_altitude_km;
        distant.light_direction = sun.direction;
        distant.light_illuminance = Vec3{std::max(sun.outer_illuminance, 0.0f)};
        frame.distant_luminance = renderer::cloud_distant_sky_light_luminance(distant);
        frame.distant_sky_light = true;
    }
 // MATERIAL_VOLUMETRIC_ADVANCED_GROUND_CONTRIBUTION
 // (VolumetricCloud.usf:913-982): material-authored in the reference, opt-in here with
 // the reference's GroundAlbedo default (0.4 linear, VolumetricCloudComponent.cpp:47).
    frame.ground_contribution = options.cloud_ground_contribution;
    frame.ground_albedo = Vec3{std::clamp(options.cloud_ground_albedo, 0.0f, 1.0f)};
    return frame;
}

void make_cloud_local_lights(std::span<const GpuLight> scene_lights, u32 max_lights,
                             std::vector<renderer::CloudLocalLight>& out) {
 // CLOUD_SAMPLE_LOCAL_LIGHTS (VolumetricCloud.usf:1188-1298): the scene's
 // point lights become the march's local lights. the reference's
 // `VolumetricScatteringIntensity` defaults to 1 per light
 // (DirectionalLightComponent-side property); the project's point lights do
 // not carry the property, so every light contributes with intensity 1.
    out.clear();
    for (const GpuLight& light : scene_lights) {
        if (out.size() >= max_lights) {
            break;
        }
 // Only point lights (direction_type.w == 0 marks a point light in the
 // scene's light encoding).
        if (light.direction_type.w > 0.5f) {
            continue;
        }
        renderer::CloudLocalLight local;
        local.position = light.position_range.xyz();
        local.color = Vec3{std::max(light.color_intensity.x, 0.0f),
                           std::max(light.color_intensity.y, 0.0f),
                           std::max(light.color_intensity.z, 0.0f)};
        local.range = std::max(light.position_range.w, 1.0e-3f);
        local.volumetric_scattering_intensity = 1.0f;
        out.push_back(local);
    }
}

} // namespace whale::pbr_sample
