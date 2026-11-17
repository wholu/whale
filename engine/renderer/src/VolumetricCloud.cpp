#include "whale/renderer/VolumetricCloud.h"

#include "whale/renderer/CloudLocalLights.h"
#include "whale/renderer/CloudPerSampleTransmittance.h"
#include "whale/renderer/CloudSecondLight.h"

#include "CloudNoiseSupport.h"
#include "whale/renderer/LightDirection.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

using cloud_noise_detail::shape_fbm;

constexpr f32 kPi = 3.14159265358979323846f;
constexpr f32 kIsotropicPhase = 1.0f / (4.0f * kPi);

f32 saturate(f32 value) { return std::clamp(value, 0.0f, 1.0f); }

f32 smoothstep01(f32 edge0, f32 edge1, f32 value) {
    const f32 t = saturate((value - edge0) / (edge1 - edge0));
    return t * t * (3.0f - 2.0f * t);
}

f32 normalized_hg(f32 g, f32 cos_theta) {
    g = std::clamp(g, -0.999f, 0.999f);
    const f32 g2 = g * g;
    const f32 denom = std::max(1.0f + g2 - 2.0f * g * cos_theta, 1.0e-4f);
    return (1.0f - g2) / (4.0f * kPi * denom * std::sqrt(denom));
}

} // namespace

bool cloud_layer_valid(const CloudLayerParams& layer) {
    return std::isfinite(layer.planet_radius_km) && layer.planet_radius_km > 0.0f &&
           std::isfinite(layer.bottom_altitude_km) && layer.bottom_altitude_km >= 0.0f &&
           std::isfinite(layer.layer_height_km) && layer.layer_height_km > 0.0f &&
           std::isfinite(layer.density) && layer.density >= 0.0f &&
           std::isfinite(layer.tracing_max_m) && layer.tracing_max_m > 0.0f &&
           layer.sample_count_max > 0 && layer.sample_count_min <= layer.sample_count_max;
}

CloudSphereHit ray_sphere_hit(const Vec3& origin, const Vec3& direction, const Vec3& center,
                              f32 radius) {
    CloudSphereHit result;
    if (!(radius > 0.0f)) {
        return result;
    }
    const Vec3 offset = origin - center;
    const f32 b = dot(offset, direction);
    const f32 c = dot(offset, offset) - radius * radius;
    const f32 discriminant = b * b - c;
    if (discriminant < 0.0f) {
        return result;
    }
    const f32 root = std::sqrt(discriminant);
    result.hit = true;
    result.near_distance = -b - root;
    result.far_distance = -b + root;
    return result;
}

bool cloud_shell_range(const Vec3& camera_m, const Vec3& direction,
                       const CloudLayerParams& layer, f32& t_min_m, f32& t_max_m) {
    if (!cloud_layer_valid(layer)) {
        return false;
    }
    const Vec3 ray = normalize(direction);
    if (length_squared(ray) <= 0.0f) {
        return false;
    }

    const f32 planet_radius_m = layer.planet_radius_km * 1000.0f;
    const Vec3 center{0.0f, -planet_radius_m, 0.0f};
    const f32 bottom_radius_m = planet_radius_m + layer.bottom_altitude_km * 1000.0f;
    const f32 top_radius_m = bottom_radius_m + layer.layer_height_km * 1000.0f;

 // Mirror the reference's tTop2/tBottom2 selection in VolumetricCloud.usf:502-535. The camera may be
 // outside both shells, between them, or inside the layer; the near/far selection below keeps
 // the visible portion in every case.
    const CloudSphereHit top = ray_sphere_hit(camera_m, ray, center, top_radius_m);
    if (!top.hit) {
        return false;
    }
    const CloudSphereHit bottom = ray_sphere_hit(camera_m, ray, center, bottom_radius_m);

    f32 range_min = 0.0f;
    f32 range_max = 0.0f;
    if (bottom.hit) {
        const bool top_in_front = top.near_distance > 0.0f && top.far_distance > 0.0f;
        const bool bottom_in_front =
            bottom.near_distance > 0.0f && bottom.far_distance > 0.0f;
        f32 temp_top = top_in_front ? std::min(top.near_distance, top.far_distance)
                                    : std::max(top.near_distance, top.far_distance);
        const f32 temp_bottom = bottom_in_front
                                    ? std::min(bottom.near_distance, bottom.far_distance)
                                    : std::max(bottom.near_distance, bottom.far_distance);
        if (bottom_in_front) {
            temp_top = std::max(0.0f, std::min(top.near_distance, top.far_distance));
        }
        range_min = std::min(temp_bottom, temp_top);
        range_max = std::max(temp_bottom, temp_top);
    } else {
        range_min = top.near_distance;
        range_max = top.far_distance;
    }

    t_min_m = std::max(0.0f, range_min);
    t_max_m = std::max(0.0f, range_max);
    return t_max_m > t_min_m;
}

f32 cloud_normalized_altitude(const Vec3& position_m, const CloudLayerParams& layer) {
    const f32 planet_radius_m = layer.planet_radius_km * 1000.0f;
    const Vec3 center{0.0f, -planet_radius_m, 0.0f};
    const f32 altitude_m = length(position_m - center) - planet_radius_m;
    return (altitude_m - layer.bottom_altitude_km * 1000.0f) /
           (layer.layer_height_km * 1000.0f);
}

f32 cloud_density_at(const Vec3& position_m, const CloudLayerParams& layer, f32 time_s) {
    const f32 altitude = cloud_normalized_altitude(position_m, layer);
    if (altitude <= 0.0f || altitude >= 1.0f) {
        return 0.0f;
    }
    const f32 coverage = saturate(layer.coverage);
    if (coverage <= 0.0f || layer.density <= 0.0f) {
        return 0.0f;
    }

    Vec3 shape_position = position_m * layer.shape_scale;
    shape_position.x += layer.wind.x * time_s * layer.shape_scale;
    shape_position.z += layer.wind.y * time_s * layer.shape_scale;
    const f32 shape = shape_fbm(shape_position);

 // the reference's cloud material graph turns coverage into a threshold on the shape field; the divisor
 // keeps the transition soft when coverage is small.
    const f32 base = saturate((shape - (1.0f - coverage)) / std::max(coverage, 0.05f));
    const f32 profile =
        smoothstep01(0.0f, 0.10f, altitude) * (1.0f - smoothstep01(0.62f, 1.0f, altitude));

    const Vec3 detail_position =
        position_m * layer.detail_scale + Vec3{17.0f, 5.0f, 11.0f};
    const f32 detail = shape_fbm(detail_position) * layer.erosion * (1.0f - altitude);
    return layer.density * profile * saturate(base - detail);
}

f32 henyey_greenstein_phase(f32 g, f32 cos_theta) {
    return normalized_hg(g, std::clamp(cos_theta, -1.0f, 1.0f));
}

f32 cloud_phase(const CloudLayerParams& layer, f32 cos_theta) {
    const f32 g0 = std::clamp(layer.phase_g, -0.999f, 0.999f);
    const f32 g1 = std::clamp(layer.phase_g2, -0.999f, 0.999f);
    const f32 blend = saturate(layer.phase_blend);
    const f32 lobe0 = henyey_greenstein_phase(g0, cos_theta);
    const f32 lobe1 = henyey_greenstein_phase(g1, cos_theta);
    return lobe0 + blend * (lobe1 - lobe0);
}

u32 cloud_sample_count(const CloudLayerParams& layer, f32 span_m) {
    if (span_m <= 0.0f || layer.sample_count_max == 0) {
        return 0;
    }
    const f32 distance_term =
        saturate(span_m / std::max(layer.sample_count_distance_m, 1.0f));
    const f32 count =
        std::max(static_cast<f32>(layer.sample_count_min),
                 static_cast<f32>(layer.sample_count_max) * distance_term);
    const u32 rounded = static_cast<u32>(count + 0.5f);
    return std::clamp(rounded, layer.sample_count_min, layer.sample_count_max);
}

CloudTraceResult trace_cloud_ray(const Vec3& camera_m, const Vec3& direction,
                                 const CloudLayerParams& layer, const CloudSun& sun,
                                 f32 scene_depth_m, f32 time_s, f32 jitter,
                                 const CloudPerSampleTransmittanceParams& per_sample,
                                 const CloudSecondLightParams* light1,
                                 std::span<const CloudLocalLight> local_lights,
                                 f32 local_lights_shadow_sample_count,
                                 const CloudGroundContributionParams* ground) {
    CloudTraceResult result;
    const Vec3 ray = normalize(direction);
    if (length_squared(ray) <= 0.0f || !cloud_layer_valid(layer)) {
        return result;
    }

    f32 t_min = 0.0f;
    f32 t_max = 0.0f;
    if (!cloud_shell_range(camera_m, ray, layer, t_min, t_max)) {
        return result;
    }

 // VolumetricCloud.usf:586-613: nothing in front of the opaque surface is traced, and the
 // ray is clipped to the scene depth when the cloud layer continues behind it.
    if (scene_depth_m > 0.0f) {
        if (scene_depth_m <= t_min) {
            return result;
        }
        t_max = std::min(t_max, scene_depth_m);
    }

    t_min = std::max(t_min, layer.tracing_start_m);
    t_max = std::min(t_max, t_min + layer.tracing_max_m);
    if (t_max <= t_min) {
        return result;
    }

    const u32 step_count = std::max(1u, cloud_sample_count(layer, t_max - t_min));
    const f32 step = (t_max - t_min) / static_cast<f32>(step_count);
    f32 t = t_min + std::clamp(jitter, 0.0f, 0.999f) * step;

    const Vec3 sun_direction = safe_light_direction(sun.direction);
 // VolumetricCloud.usf:620-624: the per-sample permutation switches the light
 // to the outer-space illuminance; otherwise the on-ground post-transmittance
 // pair stays, and the per-sample term is exactly 1.
    const Vec3 sun_rgb =
        per_sample.enabled
            ? Vec3::one() * std::max(sun.outer_illuminance, 0.0f)
            : Vec3{std::max(sun.color.x, 0.0f), std::max(sun.color.y, 0.0f),
                   std::max(sun.color.z, 0.0f)} *
                  std::max(sun.illuminance, 0.0f);
    const Vec3 albedo{std::max(layer.albedo.x, 0.0f), std::max(layer.albedo.y, 0.0f),
                      std::max(layer.albedo.z, 0.0f)};

    const u32 octave_count =
        std::clamp(1u + layer.multi_scatter_octaves, 1u, kCloudMaxOctaves);
    f32 scattering_scale[kCloudMaxOctaves]{1.0f, 0.0f, 0.0f, 0.0f};
    f32 extinction_scale[kCloudMaxOctaves]{1.0f, 0.0f, 0.0f, 0.0f};
    f32 phase_blend[kCloudMaxOctaves]{1.0f, 0.0f, 0.0f, 0.0f};
    {
        f32 contribution = saturate(layer.multi_scatter_contribution);
        f32 extinction = saturate(layer.multi_scatter_extinction);
        for (u32 ms = 1; ms < octave_count; ++ms) {
            scattering_scale[ms] = scattering_scale[ms - 1] * contribution;
            extinction_scale[ms] = extinction_scale[ms - 1] * extinction;
            contribution *= contribution;
            extinction *= extinction;
        }
        f32 phase_factor = saturate(layer.multi_scatter_phase);
        for (u32 ms = 1; ms < octave_count; ++ms) {
            phase_blend[ms] = phase_factor;
            phase_factor *= phase_factor;
        }
    }

    f32 weighted_depth = 0.0f;
    f32 depth_weight = 0.0f;

    for (u32 sample = 0; sample < step_count; ++sample) {
        const Vec3 position = camera_m + ray * t;
        const f32 density = cloud_density_at(position, layer, time_s);
        if (density > 1.0e-6f) {
            const f32 altitude = cloud_normalized_altitude(position, layer);

 // Sun light march: non-linear x^2 distribution, exactly as the reference's ray marched volume
 // shadow integrator (VolumetricCloud.usf:929-948). The extra samples are packed near
 // the sample point where density variation matters most.
            f32 optical_depth = 0.0f;
            if (layer.shadow_steps > 0 && layer.shadow_distance_m > 0.0f) {
                f32 previous = 0.0f;
                for (u32 shadow = 1; shadow <= layer.shadow_steps; ++shadow) {
                    const f32 norm = static_cast<f32>(shadow) /
                                     static_cast<f32>(layer.shadow_steps);
                    const f32 current = norm * norm;
                    const f32 delta = current - previous;
                    const f32 distance = layer.shadow_distance_m * (current - 0.5f * delta);
                    optical_depth +=
                        cloud_density_at(position + sun_direction * distance, layer, time_s) *
                        layer.shadow_distance_m * delta;
                    previous = current;
                }
            }

            const f32 base_phase = cloud_phase(layer, -dot(ray, sun_direction));
 // VolumetricCloud.usf:869-873: the atmosphere transmittance is
 // re-evaluated at every sample position when the permutation is on;
 // off, it is exactly 1 (VolumetricCloud.usf:875-877). the reference applies it
 // through PMC.TransmittanceToLight0[ms], which multiplies the phase
 // term only - the distant/ambient luminance is not attenuated
 // (VolumetricCloud.usf:1311-1321).
            const Vec3 atmosphere_transmittance =
                cloud_atmosphere_transmittance_to_light(position, sun_direction, per_sample);
            Vec3 ambient =
                sun_rgb * (layer.ambient * saturate(layer.bottom_visibility + altitude));
            if (ground != nullptr && ground->enabled) {
 // MATERIAL_VOLUMETRIC_ADVANCED_GROUND_CONTRIBUTION
 // (VolumetricCloud.usf:913-982): the ground bounce grows the
 // octave-zero ambient, reusing the per-sample transmittance terms
 // (975-977). The shadow march runs toward the ground over
 // min(5 km, altitude in layer) with five x^2-distributed samples
 // (919-948); the Lambert BRDF uses Light0Direction and GroundAlbedo
 // (971-973, default 0.4 linear, VolumetricCloudComponent.cpp:47).
                const f32 altitude_in_layer_m = altitude * layer.layer_height_km * 1000.0f;
                const Vec3 light1_direction =
                    cloud_second_light_enabled_for_cloud(light1)
                        ? safe_light_direction(light1->direction)
                        : Vec3::unit_y();
                const Vec3 light1_illuminance =
                    cloud_second_light_enabled_for_cloud(light1)
                        ? cloud_second_light_illuminance_final(light1, per_sample.enabled)
                        : Vec3::zero();
                const Vec3 light1_transmittance = cloud_second_light_transmittance(
                    position, light1, per_sample.enabled, per_sample.bottom_radius_km,
                    per_sample.top_radius_km);
                ambient += cloud_ground_contribution_scattered(
 *ground, layer, position, altitude_in_layer_m, sun_direction, sun_rgb,
                    light1_direction, light1_illuminance, atmosphere_transmittance,
                    light1_transmittance, time_s, jitter);
            }

 // the reference weights the front-depth average with the view transmittance *before* the
 // current segment (VolumetricCloud.usf:1171-1182 evaluates tAPWeight ahead of the
 // integrator at 1304-1386), so the weight is captured here.
            const f32 weight = std::min(result.transmittance, 1.0f);

 // the reference integrates every octave against the same view transmittance, then only octave
 // zero updates it (VolumetricCloud.usf:1304-1386).
 //
 // CLOUD_SAMPLE_SECOND_LIGHT (VolumetricCloud.usf:1311-1321): light1
 // adds `TransmittanceToLight1 * Light1IlluminanceFinal * Phase1[ms]`
 // with the same material phase toward light1's direction. The cloud
 // shadow march (section C, 1006-1022) only attenuates light0, so
 // light1 carries no cloud optical depth - the atmosphere term only.
            Vec3 light1_rgb = Vec3::zero();
            f32 light1_phase = 0.0f;
            Vec3 light1_transmittance = Vec3::one();
            if (cloud_second_light_enabled_for_cloud(light1)) {
                light1_rgb = cloud_second_light_illuminance_final(light1, per_sample.enabled);
                const Vec3 light1_direction = safe_light_direction(light1->direction);
                light1_phase = cloud_phase(layer, -dot(ray, light1_direction));
                light1_transmittance = cloud_second_light_transmittance(
                    position, light1, per_sample.enabled, per_sample.bottom_radius_km,
                    per_sample.top_radius_km);
            }
 // CLOUD_SAMPLE_LOCAL_LIGHTS (VolumetricCloud.usf:1188-1298): the
 // per-octave local-light sum at this sample, before the scattering
 // coefficient (VolumetricCloud.usf:1330).
            const Vec4 local_scattered = cloud_local_lights_scattered(
                local_lights, position, layer, time_s, local_lights_shadow_sample_count,
                octave_count, extinction_scale, jitter);
            for (int ms = static_cast<int>(octave_count) - 1; ms >= 0; --ms) {
                const f32 sigma_e =
                    std::max(density * extinction_scale[static_cast<u32>(ms)], 1.0e-6f);
                const Vec3 sigma_s = albedo * (density * scattering_scale[static_cast<u32>(ms)]);
                const f32 phase = ms == 0 ? base_phase
                                          : kIsotropicPhase +
                                                (base_phase - kIsotropicPhase) *
                                                    phase_blend[static_cast<u32>(ms)];
                const Vec3 light =
                    sun_rgb * (atmosphere_transmittance * phase *
                               std::exp(-optical_depth *
                                        extinction_scale[static_cast<u32>(ms)]));
                Vec3 source = (light + (ms == 0 ? ambient : Vec3{})) * sigma_s;
                if (cloud_second_light_enabled_for_cloud(light1)) {
 // PMPC.Phase1[ms] = lerp(Isotropic, Phase1, MsPhaseFactor)
 // (VolumetricCloud.usf:410-412), mirroring the light0 octaves.
                    const f32 phase1 =
                        ms == 0 ? light1_phase
                                : kIsotropicPhase +
                                      (light1_phase - kIsotropicPhase) *
                                          phase_blend[static_cast<u32>(ms)];
                    const Vec3 light1_source =
                        light1_rgb * (light1_transmittance * phase1) * sigma_s;
                    source += light1_source;
                }
                if (!local_lights.empty()) {
 // CLOUD_SAMPLE_LOCAL_LIGHTS (VolumetricCloud.usf:1323-1325):
 // the local-light sum joins SunSkyLuminance, which the
 // scattering coefficient multiplies at 1330 before the segment
 // integral.
                    source += Vec3{local_scattered.x, local_scattered.y, local_scattered.z} *
                              sigma_s;
                }
                const f32 segment_transmittance = std::exp(-sigma_e * step);
 // Frostbite's analytic segment integral, also used by the reference at
 // VolumetricCloud.usf:1342-1350: (S - S*T) / sigma_e.
                const Vec3 integral = (source - source * segment_transmittance) / sigma_e;
                result.scattered += integral * result.transmittance;
                if (ms == 0) {
                    result.transmittance *= segment_transmittance;
                }
            }

            weighted_depth += t * weight;
            depth_weight += weight;
        }

        t += step;
        if (result.transmittance < layer.stop_transmittance) {
            break;
        }
    }

    if (depth_weight > 0.0f) {
        result.front_depth_m = weighted_depth / depth_weight;
    }
    result.transmittance = saturate(result.transmittance);
    return result;
}

Vec3 composite_cloud_over_scene(const Vec3& scene, const CloudTraceResult& cloud,
                                f32 scene_distance_m, f32 soft_blend_m) {
    if (!cloud.hit_cloud()) {
        return scene;
    }
    f32 blend = 1.0f;
    if (scene_distance_m > 0.0f) {
        const f32 inside = scene_distance_m - cloud.front_depth_m;
        if (inside <= 0.0f) {
            return scene;
        }
        blend = saturate(inside / std::max(soft_blend_m, 1.0e-3f));
    }
    const f32 transmittance = 1.0f - (1.0f - cloud.transmittance) * blend;
    return cloud.scattered * blend + scene * transmittance;
}

} // namespace whale::renderer

