#ifndef WHALE_VOLUMETRIC_CLOUD_MARCH_GLSL
#define WHALE_VOLUMETRIC_CLOUD_MARCH_GLSL

// Shared body of the volumetric cloud ray march, in two permutations.
//
// * spherical planet shell entry/exit selection (lines 502-535),
// * scene-depth clamping (lines 586-613),
// * distance-based adaptive sample count (lines 684-693),
// * blue-noise-style per-pixel jitter (lines 772-780),
// * x^2-distributed sun light march (lines 929-948),
// * dual-lobe Henyey-Greenstein phase (lines 312-320),
// * multi-scattering octaves (lines 359-416) and Frostbite's analytic segment integral
// (lines 1342-1350).
//
// Permutations: `shaders/glsl/volumetric_cloud.comp` includes this header once with
// `WHALE_CLOUD_PER_SAMPLE_TRANSMITTANCE` undefined, and
// `shaders/glsl/volumetric_cloud_per_sample.comp` includes it with the macro defined - the
// same two-way permutation the reference compiles from one source
// (`FCloudPerSampleAtmosphereTransmittance`, VolumetricCloudRendering.cpp:2447). The
// default permutation keeps the pre-permutation source text verbatim, so the disabled
// path stays byte-identical.
//
// Units: world positions and densities are metres; layer altitudes and planet radius are
// kilometres. One invocation per half-resolution pixel; writes premultiplied scattering and
// transmittance to cloud_color, and a normalised front depth to cloud_depth.
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

#include "cloud_field.glsl"

layout(set = 0, binding = 0, std140) uniform CloudUniforms {
    vec4 camera_position;  // xyz, time seconds
    vec4 camera_forward;   // xyz, tan_half_fov
    vec4 camera_right;     // xyz * tan_half_fov * aspect
    vec4 camera_up;        // xyz * tan_half_fov
    vec4 sun_direction;    // xyz (toward sun), illuminance
    vec4 sun_color;        // rgb, phase g
    vec4 albedo;           // rgb
    vec4 layer;            // planet radius km, bottom altitude km, layer height km, density
    vec4 shape;            // coverage, shape scale, detail scale, erosion
    vec4 phase;            // phase g2, phase blend, multi-scatter contribution, ms extinction
    vec4 multi;            // ms phase factor, ambient, bottom visibility, octave count
    vec4 tracing;          // tracing max m, shadow distance m, sample min, sample max
    vec4 sampling;         // sample count distance m, shadow steps, stop transmittance, start m
    vec4 grid;             // trace width, trace height, full width, full height
    vec4 misc;             // near plane, far plane, wind x, wind z
    vec4 noise;            // mode, flipbook tiles x, tiles y, frame count
    vec4 noise_scale;      // x noise-lattice units per flipbook tile
#ifdef WHALE_CLOUD_PER_SAMPLE_TRANSMITTANCE
 // Only the per-sample permutation declares this member; the default shader
 // keeps the pre-permutation block so the disabled path stays byte-identical.
    vec4 atmosphere;       // y bottom radius km, z top radius km,
 // w outer-space illuminance (VolumetricCloud.usf:620-624)
#endif
#ifdef WHALE_CLOUD_SAMPLE_SECOND_LIGHT
 // CLOUD_SAMPLE_SECOND_LIGHT (VolumetricCloud.usf:626-644): the second
 // atmosphere light's direction and final illuminance (already scaled by
 // AtmosphericLightCloudScatteredLuminanceScale[1] on the host, so the shader
 // never re-derives the gate).
    vec4 light1_direction; // xyz toward light1, w unused
    vec4 light1_color;     // rgb final illuminance, w unused
#endif
#ifdef WHALE_CLOUD_SAMPLE_LOCAL_LIGHTS
 // CLOUD_SAMPLE_LOCAL_LIGHTS (VolumetricCloud.usf:1188-1298): the scene's
 // local (point) lights. xyz = position, w = range; rgb = colour x intensity,
 // w = volumetric scattering intensity. Count lives in local_light_params.x.
    vec4 local_lights[4];
    vec4 local_light_colors[4];
    vec4 local_light_params; // x count, y shadow sample count, z/w unused
#endif
#ifdef WHALE_CLOUD_DISTANT_SKY_LIGHT
 // the reference's distant sky light luminance (VolumetricCloud.usf:693-714, 891-900).
 // rgb = luminance, w = enabled.
    vec4 distant_light;
#endif
#ifdef WHALE_CLOUD_GROUND_CONTRIBUTION
 // MATERIAL_VOLUMETRIC_ADVANCED_GROUND_CONTRIBUTION
 // (VolumetricCloud.usf:913-982). rgb = GroundAlbedo, w = enabled.
    vec4 ground_contribution;
#endif
} cloud;

layout(set = 0, binding = 1) uniform sampler2D scene_depth;
layout(set = 0, binding = 2, rgba16f) uniform writeonly image2D cloud_color_out;
layout(set = 0, binding = 3, rgba16f) uniform writeonly image2D cloud_depth_out;
// Baked shape/detail volume (RGBA8 flipbook). Mode 0 in `cloud.noise.x` keeps the procedural
// branch; the binding still holds the 1x1 fallback texel then.
layout(set = 0, binding = 4) uniform sampler2D cloud_noise_texture;
#ifdef WHALE_CLOUD_PER_SAMPLE_TRANSMITTANCE
// Per-sample atmosphere transmittance (CLOUD_PER_SAMPLE_ATMOSPHERE_TRANSMITTANCE,
// VolumetricCloud.usf:869-873). Sampled through the same Bruneton parameterisation
// the sky bake uses.
layout(set = 0, binding = 5) uniform sampler2D atmosphere_transmittance;

#include "atmosphere.glsl"
#endif

const float PI = 3.14159265358979323846;
const float ISOTROPIC_PHASE = 1.0 / (4.0 * PI);

float saturate(float value) { return clamp(value, 0.0, 1.0); }

CloudField cloud_field_params() {
    return CloudField(cloud.layer, cloud.shape, vec2(cloud.misc.z, cloud.misc.w), cloud.noise,
                      cloud.noise_scale);
}

float normalized_hg(float g, float cos_theta) {
    g = clamp(g, -0.999, 0.999);
    const float g2 = g * g;
    const float denom = max(1.0 + g2 - 2.0 * g * cos_theta, 1.0e-4);
    return (1.0 - g2) / (4.0 * PI * denom * sqrt(denom));
}

// the reference's SamplePhaseFunction (VolumetricCloud.usf:312-320) blends two HG lobes; the caller
// negates the cosine because Raydir is an "in" direction.
float cloud_phase(float cos_theta) {
    const float g0 = clamp(cloud.sun_color.w, -0.999, 0.999);
    const float g1 = clamp(cloud.phase.x, -0.999, 0.999);
    const float blend = saturate(cloud.phase.y);
    const float lobe0 = normalized_hg(g0, cos_theta);
    const float lobe1 = normalized_hg(g1, cos_theta);
    return lobe0 + blend * (lobe1 - lobe0);
}

// Linearises the standard (non-reversed) sample depth and returns the ray distance. Sky pixels
// are treated as infinitely far so the shell itself bounds the march.
float scene_distance_m(vec2 uv, vec3 ray_dir) {
    const float depth = texture(scene_depth, uv).r;
    if (depth >= 0.999999) {
        return 1.0e9;
    }
    const float near_plane = max(cloud.misc.x, 1.0e-4);
    const float far_plane = max(cloud.misc.y, near_plane + 1.0e-4);
    const float view_z =
        (near_plane * far_plane) / max(far_plane - depth * (far_plane - near_plane), 1.0e-6);
    return view_z / max(dot(ray_dir, cloud.camera_forward.xyz), 1.0e-4);
}

void volumetric_cloud_march(uvec3 global_id) {
    const ivec2 pixel = ivec2(global_id.xy);
    const ivec2 trace_size = ivec2(cloud.grid.xy);
    if (any(greaterThanEqual(pixel, trace_size))) {
        return;
    }

    const vec2 uv = (vec2(pixel) + 0.5) / vec2(trace_size);
    const vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const vec3 camera = cloud.camera_position.xyz;
    const vec3 ray = normalize(cloud.camera_forward.xyz + cloud.camera_right.xyz * ndc.x +
                               cloud.camera_up.xyz * ndc.y);
    const float time = cloud.camera_position.w;
    float t_min_km = 0.0;
    float t_max_km = 0.0;
    if (!cloud_shell_range(camera * 0.001, ray, cloud.layer, t_min_km, t_max_km)) {
        imageStore(cloud_color_out, pixel, vec4(0.0, 0.0, 0.0, 1.0));
        imageStore(cloud_depth_out, pixel, vec4(0.0));
        return;
    }

    float t_min = max(0.0, t_min_km) * 1000.0;
    float t_max = max(0.0, t_max_km) * 1000.0;
    const float scene_dist = scene_distance_m(uv, ray);
    if (scene_dist <= t_min) {
        imageStore(cloud_color_out, pixel, vec4(0.0, 0.0, 0.0, 1.0));
        imageStore(cloud_depth_out, pixel, vec4(0.0));
        return;
    }
    t_max = min(t_max, scene_dist);
    t_min = max(t_min, cloud.sampling.w);
    t_max = min(t_max, t_min + cloud.tracing.x);
    if (t_max <= t_min) {
        imageStore(cloud_color_out, pixel, vec4(0.0, 0.0, 0.0, 1.0));
        imageStore(cloud_depth_out, pixel, vec4(0.0));
        return;
    }

    const float span = t_max - t_min;
    float step_count =
        max(cloud.tracing.z, cloud.tracing.w * saturate(span / max(cloud.sampling.x, 1.0)));
    step_count = min(step_count, cloud.tracing.w);
    const uint steps = uint(max(step_count, 1.0));
    const float dt = span / float(steps);

 // Blue-noise-style per-pixel offset, matching the reference's use of BlueNoiseScalar in
 // VolumetricCloud.usf:776-780.
    const float jitter = fract(52.9829189 *
                               fract(dot(vec2(pixel) + time * 5.588238,
                                         vec2(0.06711056, 0.00583715))));
    float t = t_min + jitter * dt;

    const vec3 sun_direction = normalize(cloud.sun_direction.xyz);
#ifdef WHALE_CLOUD_PER_SAMPLE_TRANSMITTANCE
 // VolumetricCloud.usf:620-624: the permutation switches the light to the
 // outer-space illuminance (white colour; `sun_color` carries the on-ground
 // transmittance in the default shader). The combined shader also serves the
 // per-sample-off frames, so the host gates the sub-behaviour with
 // cloud.atmosphere.x.
    const bool per_sample_active = cloud.atmosphere.x > 0.5;
    const float sun_illuminance = per_sample_active
                                      ? max(cloud.atmosphere.w, 0.0)
                                      : max(cloud.sun_direction.w, 0.0);
    const vec3 sun_rgb = per_sample_active
                             ? vec3(sun_illuminance)
                             : max(cloud.sun_color.rgb, vec3(0.0)) * sun_illuminance;
#else
    const float sun_illuminance = max(cloud.sun_direction.w, 0.0);
    const vec3 sun_rgb = max(cloud.sun_color.rgb, vec3(0.0)) * sun_illuminance;
#endif
    const vec3 albedo = max(cloud.albedo.rgb, vec3(0.0));

    const int octave_count = int(clamp(cloud.multi.w, 1.0, 4.0));
    float scattering_scale[4];
    float extinction_scale[4];
    float phase_blend[4];
    scattering_scale[0] = 1.0;
    extinction_scale[0] = 1.0;
    phase_blend[0] = 1.0;
    {
        float contribution = saturate(cloud.phase.z);
        float extinction = saturate(cloud.phase.w);
        for (int ms = 1; ms < 4; ++ms) {
            scattering_scale[ms] = scattering_scale[ms - 1] * contribution;
            extinction_scale[ms] = extinction_scale[ms - 1] * extinction;
            contribution *= contribution;
            extinction *= extinction;
        }
        float phase_factor = saturate(cloud.multi.x);
        for (int ms = 1; ms < 4; ++ms) {
            phase_blend[ms] = phase_factor;
            phase_factor *= phase_factor;
        }
    }

    vec3 scattered = vec3(0.0);
    float transmittance = 1.0;
    float weighted_depth = 0.0;
    float depth_weight = 0.0;

    for (uint sample_index = 0; sample_index < steps; ++sample_index) {
        const vec3 position = camera + ray * t;
        const float density =
            cloud_field_density(position, cloud_field_params(), time, cloud_noise_texture);
        if (density > 1.0e-6) {
            const float altitude = clamp(
                (length(position - vec3(0.0, -cloud.layer.x * 1000.0, 0.0)) -
                 cloud.layer.x * 1000.0 - cloud.layer.y * 1000.0) /
                    (cloud.layer.z * 1000.0),
                0.0, 1.0);

            float optical_depth = 0.0;
            const float shadow_steps = max(cloud.sampling.y, 0.0);
            if (shadow_steps > 0.0 && cloud.tracing.y > 0.0) {
                float previous = 0.0;
                for (uint shadow = 1; shadow <= uint(shadow_steps); ++shadow) {
                    const float norm = float(shadow) / shadow_steps;
                    const float current = norm * norm;
                    const float delta = current - previous;
                    const float distance = cloud.tracing.y * (current - 0.5 * delta);
                    optical_depth +=
                        cloud_field_density(position + sun_direction * distance,
                                            cloud_field_params(), time,
                                            cloud_noise_texture) *
                        cloud.tracing.y * delta;
                    previous = current;
                }
            }

            const float base_phase = cloud_phase(-dot(ray, sun_direction));
#ifdef WHALE_CLOUD_SAMPLE_LOCAL_LIGHTS
 // CLOUD_SAMPLE_LOCAL_LIGHTS (VolumetricCloud.usf:1188-1298): the
 // per-octave local-light sum at this sample. The shadow march runs
 // toward each light through the same density field; the phase is the
 // isotropic one (VolumetricCloud.usf:1292, the reference's own TODO) and the
 // scattering coefficient is applied at the source below (1330).
            vec4 local_scattered = vec4(0.0);
            const int local_light_count = min(int(cloud.local_light_params.x + 0.5), 4);
            const float local_shadow_steps = max(cloud.local_light_params.y, 1.0);
            for (int light_index = 0; light_index < local_light_count; ++light_index) {
                const vec4 light_position = cloud.local_lights[light_index];
                const vec4 light_color = cloud.local_light_colors[light_index];
                if (light_color.w <= 0.0) {
 // VolumetricCloud.usf:1212-1214: the volumetric scattering
 // intensity gates the light.
                    continue;
                }
                const vec3 to_light = light_position.xyz - position;
                const float distance = length(to_light);
                const float range = max(light_position.w, 1.0e-3);
                if (distance >= range) {
                    continue;
                }
                const vec3 sample_to_light = to_light / max(distance, 1.0e-4);
 // The project's point-light window (pbr.frag:338-340).
                float radial = saturate(1.0 - pow(distance / range, 4.0));
                radial *= radial;
                const float attenuation = radial / max(distance * distance, 1.0e-4);
                if (attenuation <= 0.0) {
 // VolumetricCloud.usf:1236-1239.
                    continue;
                }
 // VolumetricCloud.usf:1257-1283: x^2-distributed shadow march
 // toward the light through the same density field.
                float extinction_acc[4];
                for (int ms = 0; ms < 4; ++ms) {
                    extinction_acc[ms] = 0.0;
                }
                float previous = 0.0;
                const int shadow_steps = int(local_shadow_steps);
                for (int shadow = 0; shadow < shadow_steps; ++shadow) {
                    const float norm = (float(shadow) + 0.5) / local_shadow_steps;
                    const float current = min(norm * norm, 1.0);
                    const float delta = current - previous;
                    previous = current;
                    if (delta <= 0.0) {
                        continue;
                    }
                    const vec3 shadow_position =
                        position + sample_to_light * (distance * current);
                    const float density = cloud_field_density(shadow_position,
                                                              cloud_field_params(), time,
                                                              cloud_noise_texture);
                    const float shadow_dt = distance * delta;
                    for (int ms = 0; ms < 4; ++ms) {
                        extinction_acc[ms] += density * extinction_scale[ms] * shadow_dt;
                    }
                }
 // VolumetricCloud.usf:1285-1294: per-octave transmittance, then the
 // isotropic-phase sum. The scattering coefficient is applied at the
 // source below (VolumetricCloud.usf:1330).
                for (int ms = 0; ms < 4; ++ms) {
                    const float transmittance = exp(-extinction_acc[ms]);
                    const float contribution =
                        light_color.w * attenuation * ISOTROPIC_PHASE * transmittance;
                    local_scattered += vec4(light_color.rgb * contribution, 0.0);
                }
            }
#endif
#ifdef WHALE_CLOUD_SAMPLE_SECOND_LIGHT
 // CLOUD_SAMPLE_SECOND_LIGHT: Phase1 shares the material's phase
 // parameters but points at light1 (VolumetricCloud.usf:741-752,
 // 861-863). The cloud shadow march only attenuates light0
 // (VolumetricCloud.usf:1006-1022), so light1 carries no cloud optical
 // depth.
            const vec3 light1_direction = normalize(cloud.light1_direction.xyz);
            const float light1_phase = cloud_phase(-dot(ray, light1_direction));
 // VolumetricCloud.usf:878-885: with the per-sample permutation on,
 // light1's atmosphere transmittance is re-evaluated per sample along
 // light1's direction; off, it is exactly 1. The second-light shader
 // defines both macros and reads the runtime flag the host writes.
            vec3 light1_transmittance = vec3(1.0);
            if (cloud.atmosphere.x > 0.5) {
                const vec3 planet_center_to_sample_km_1 =
                    (position - vec3(0.0, -cloud.atmosphere.y * 1000.0, 0.0)) * 0.001;
                const float sample_radius_1 = length(planet_center_to_sample_km_1);
                const float sample_height_1 =
                    max(sample_radius_1 - cloud.atmosphere.y, 0.0);
                const float light1_zenith_cos =
                    dot(light1_direction,
                        planet_center_to_sample_km_1 / max(sample_radius_1, 1.0e-6));
                if (atmosphere_ray_sphere_nearest(planet_center_to_sample_km_1, light1_direction,
                                                  cloud.atmosphere.y) > 0.0) {
                    light1_transmittance = vec3(0.0);
                } else {
                    const vec2 lut_uv_1 =
                        atmosphere_transmittance_lut_uv(sample_height_1, light1_zenith_cos);
                    light1_transmittance =
                        max(texture(atmosphere_transmittance, lut_uv_1).rgb, vec3(0.0));
                }
            }
#endif
#ifdef WHALE_CLOUD_PER_SAMPLE_TRANSMITTANCE
 // VolumetricCloud.usf:869-873: re-evaluate the atmosphere transmittance
 // at this sample through the planet shadow + LUT lookup. It rides
 // PMC.TransmittanceToLight0[ms], which multiplies the phase term only -
 // the distant/ambient luminance is not attenuated
 // (VolumetricCloud.usf:1311-1321). The combined shader serves the
 // per-sample-off frames too, so the host gates this with
 // cloud.atmosphere.x.
            vec3 sample_transmittance = vec3(1.0);
            if (cloud.atmosphere.x > 0.5) {
 // VolumetricCloud.usf:867: PlanetCenterToWorldPos, kilometres.
                const vec3 planet_center_to_sample_km =
                    (position - vec3(0.0, -cloud.atmosphere.y * 1000.0, 0.0)) * 0.001;
                const float sample_radius = length(planet_center_to_sample_km);
                const float sample_height =
                    max(sample_radius - cloud.atmosphere.y, 0.0);
                const float light_zenith_cos =
                    dot(sun_direction, planet_center_to_sample_km / max(sample_radius, 1.0e-6));
 // SkyAtmosphereCommon.ush:254-258: the analytic planet shadow -
 // any positive intersection with the planet along the light ray
 // zeroes the transmittance.
                if (atmosphere_ray_sphere_nearest(planet_center_to_sample_km, sun_direction,
                                                  cloud.atmosphere.y) > 0.0) {
                    sample_transmittance = vec3(0.0);
                } else {
                    const vec2 lut_uv =
                        atmosphere_transmittance_lut_uv(sample_height, light_zenith_cos);
                    sample_transmittance =
                        max(texture(atmosphere_transmittance, lut_uv).rgb, vec3(0.0));
                }
            }
#endif
            vec3 ambient =
#ifdef WHALE_CLOUD_DISTANT_SKY_LIGHT
 // VolumetricCloud.usf:891-900: the distant sky light luminance
 // scaled by the bottom-visibility gradient, replacing the scalar
 // `sun_rgb * multi.y` approximation. The host gates the
 // sub-behaviour with distant_light.w.
                cloud.distant_light.w > 0.5
                    ? cloud.distant_light.rgb * saturate(cloud.multi.z + altitude)
                    :
#endif
                sun_rgb * (cloud.multi.y * saturate(cloud.multi.z + altitude));
#ifdef WHALE_CLOUD_GROUND_CONTRIBUTION
 // MATERIAL_VOLUMETRIC_ADVANCED_GROUND_CONTRIBUTION
 // (VolumetricCloud.usf:913-982): the ground bounce grows the
 // octave-zero ambient. The permutation is material-authored in the reference
 // (MaterialExpressionVolumetricAdvancedMaterialOutput), so this
 // too is opt-in through ground_contribution.w.
                if (cloud.ground_contribution.w > 0.5 && transmittance > 0.01) {
                    const vec3 ground_normal =
                        normalize(position - vec3(0.0, -cloud.layer.x * 1000.0, 0.0));
                    const float altitude_m = altitude * cloud.layer.z * 1000.0;
                    const float shadow_length = min(5000.0, max(altitude_m, 0.0));
                    if (shadow_length > 0.0) {
                        float optical_depth_gc = 0.0;
                        float previous_norm_gc = 0.0;
                        for (float shadow_t = 0.2; shadow_t <= 1.00001; shadow_t += 0.2) {
                            const float current_norm = shadow_t * shadow_t;
                            const float delta_norm = current_norm - previous_norm_gc;
                            const vec3 shadow_position = position - ground_normal *
                                (shadow_length * (current_norm - 0.5 * delta_norm));
                            optical_depth_gc +=
                                cloud_field_density(shadow_position, cloud_field_params(),
                                                    time, cloud_noise_texture) *
                                shadow_length * delta_norm;
                            previous_norm_gc = current_norm;
                        }
                        const float ground_n_dot_l =
                            saturate(dot(sun_direction, ground_normal));
                        const vec3 ground_to_cloud =
                            ground_n_dot_l * (cloud.ground_contribution.rgb / PI) *
                            (2.0 * PI * ISOTROPIC_PHASE);
                        const vec3 atmosphere_transmittance_to_ground0 =
                            (cloud.atmosphere.x > 0.5) ? sample_transmittance : vec3(1.0);
                        const vec3 atmosphere_transmittance_to_ground1 =
                            (cloud.atmosphere.x > 0.5) ? light1_transmittance : vec3(1.0);
                        ambient += (atmosphere_transmittance_to_ground0 * sun_rgb +
                                    atmosphere_transmittance_to_ground1 *
                                        cloud.light1_color.rgb) *
                                   ground_to_cloud * exp(-optical_depth_gc);
                    }
                }
#endif

 // the reference weights the front-depth average with the view transmittance *before* the
 // current segment (VolumetricCloud.usf:1171-1182 evaluates tAPWeight ahead of the
 // integrator at 1304-1386), so the weight is captured here.
            const float weight = min(transmittance, 1.0);

            for (int ms = 3; ms >= 0; --ms) {
                if (ms >= octave_count) {
                    continue;
                }
                const float sigma_e =
                    max(density * extinction_scale[ms], 1.0e-6);
                const vec3 sigma_s = albedo * (density * scattering_scale[ms]);
                const float phase_value =
                    ms == 0 ? base_phase
                            : mix(ISOTROPIC_PHASE, base_phase, phase_blend[ms]);
#ifdef WHALE_CLOUD_PER_SAMPLE_TRANSMITTANCE
                const vec3 light =
                    sun_rgb *
                    (phase_value * sample_transmittance *
                     exp(-optical_depth * extinction_scale[ms]));
#else
                const vec3 light =
                    sun_rgb * (phase_value * exp(-optical_depth * extinction_scale[ms]));
#endif

                vec3 source =
                    (light + (ms == 0 ? ambient : vec3(0.0))) * sigma_s;
#ifdef WHALE_CLOUD_SAMPLE_SECOND_LIGHT
 // VolumetricCloud.usf:1316-1317: light1 adds
 // `TransmittanceToLight1 * Light1IlluminanceFinal * PMPC.Phase1[ms]`.
 // PMPC.Phase1[ms] = lerp(Isotropic, Phase1, MsPhaseFactor)
 // (VolumetricCloud.usf:410-412), mirroring the light0 octaves.
                const float light1_phase_value =
                    ms == 0 ? light1_phase
                            : mix(ISOTROPIC_PHASE, light1_phase, phase_blend[ms]);
                const vec3 light1_source =
                    cloud.light1_color.rgb * (light1_transmittance * light1_phase_value) * sigma_s;
                source += light1_source;
#endif
#ifdef WHALE_CLOUD_SAMPLE_LOCAL_LIGHTS
 // VolumetricCloud.usf:1323-1325: the local-light sum joins
 // SunSkyLuminance, which the scattering coefficient multiplies at
 // 1330 before the segment integral.
                source += local_scattered.rgb * sigma_s;
#endif
                const float segment_transmittance = exp(-sigma_e * dt);
                const vec3 integral =
                    (source - source * segment_transmittance) / sigma_e;
                scattered += transmittance * integral;
                if (ms == 0) {
                    transmittance *= segment_transmittance;
                }
            }

            weighted_depth += t * weight;
            depth_weight += weight;
        }

        t += dt;
        if (transmittance < cloud.sampling.z) {
            break;
        }
    }

    const float front_depth = depth_weight > 0.0 ? weighted_depth / depth_weight : 0.0;
    const float normalized_depth = front_depth / max(cloud.tracing.x, 1.0);
    imageStore(cloud_color_out, pixel, vec4(max(scattered, vec3(0.0)), transmittance));
    imageStore(cloud_depth_out, pixel, vec4(normalized_depth, 0.0, 0.0, 1.0));
}
#endif
