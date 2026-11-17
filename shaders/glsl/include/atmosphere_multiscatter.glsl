#ifndef WHALE_ATMOSPHERE_MULTISCATTER_GLSL
#define WHALE_ATMOSPHERE_MULTISCATTER_GLSL

// Atmosphere multiple-scattering LUT bake and per-sample consumer.
//

// `MULTISCATTERING_APPROX_SAMPLING_ENABLED` branch of `IntegrateSingleScatteredLuminance`

// * the LUT bake (`atmosphere_multiscatter.comp`) integrates single scattering twice - straight
// up and straight down - with a unit white illuminance and an isotropic 1/(4*PI) phase
// (`MieRayPhase = false`, SkyAtmosphere.usf:1283-1293), or 64 sphere directions when the
// high-quality permutation is on (SkyAtmosphere.usf:1264-1280),
// * the transfer is scaled by the reference's power-serie sum `1 + r + r^2 + r^3 + r^4` with
// `r = MultiScatAs1` (SkyAtmosphere.usf:1332-1338) and by `MultiScatteringFactor`
// (default 1, SkyAtmosphereComponent.cpp:114),
// * the sky-view march then adds, per atmosphere sample,
// `sun_illuminance * lut_sample * Medium.Scattering * SkyAO_visibility`, matching
// SkyAtmosphere.usf:745-755.
//
// The CPU mirror is engine/renderer/{include,src}/AtmosphereMultiScatter.{h,cpp}: it bakes the
// pre-serie `transfer`/`MultiScatAs1` pair so tests can check the parts, and
// `multi_scattered_luminance()` applies the same serie this shader writes. Keep both in sync.
#include "atmosphere.glsl"

// the reference's sphere sample count in the high-quality permutation (SkyAtmosphere.usf:1258).
#define WHALE_MULTISCATTER_SPHERE_SAMPLES 64u
// the reference's 4*PI sphere solid angle and its isotropic phase (SkyAtmosphere.usf:1254, 594).
#define WHALE_MULTISCATTER_SPHERE_SOLID_ANGLE 12.566370614359172
#define WHALE_MULTISCATTER_ISOTROPIC_PHASE 0.07957747154594767
// SkyAtmosphere.usf:405-415: the LUT bake's compute shader has no view data, so
// `SkyAtmosphereNoise` returns this constant.
#define WHALE_MULTISCATTER_SAMPLE_OFFSET 0.3

struct MultiScatterTerm {
    vec3 luminance;         // integrated in-scattered luminance
    vec3 optical_depth_as_1; // optical depth of one scattering event
};

// the reference's analytic segment integral: `Sint = (S - S * SampleTransmittance) / max(Extinction, 1e-9)`,
// evaluated per channel.
vec3 atmosphere_segment_integral(vec3 extinction, float dt) {
    const float ex = max(extinction.x, 1.0e-9);
    const float ey = max(extinction.y, 1.0e-9);
    const float ez = max(extinction.z, 1.0e-9);
    return vec3((1.0 - exp(-ex * dt)) / ex,
                (1.0 - exp(-ey * dt)) / ey,
                (1.0 - exp(-ez * dt)) / ez);
}

// One cheap single-scattering evaluation with the exact settings the reference's LUT bake uses:
// `Ground = true`, `MieRayPhase = false`, `OneIlluminance`, a fixed march length.
//
// `direction` is the view direction and `light_direction` points toward the light. Both are Y-up
// like the rest of this project; the atmosphere model is spherically symmetric so the axis choice
// is free. `start_radius` is the radius (not the height) of the trace start, in kilometres.
MultiScatterTerm atmosphere_multiscatter_term(vec3 direction, vec3 light_direction,
                                              float start_radius, int sample_count,
                                              vec3 ground_albedo) {
    MultiScatterTerm result;
    result.luminance = vec3(0.0);
    result.optical_depth_as_1 = vec3(0.0);

    const float r = max(start_radius, WHALE_ATMO_BOTTOM_RADIUS_KM + 1.0e-3);
    const float mu = direction.y;

 // SkyAtmosphere.usf:504-536: tMax is the far top intersection, or the ground intersection
 // when the ray points down and hits the planet.
    float t_max = atmosphere_distance_to_top(r, mu);
    float t_ground = -1.0;
    if (t_max <= 0.0) {
        return result;
    }
    if (mu < 0.0) {
        const vec3 origin = vec3(0.0, r, 0.0);
        t_ground = atmosphere_ray_sphere_nearest(origin, direction, WHALE_ATMO_BOTTOM_RADIUS_KM);
        if (t_ground > 0.0) {
            t_max = min(t_max, t_ground);
        }
    }

    const float count = float(max(sample_count, 1));
    const float dt = t_max / count;
    vec3 throughput = vec3(1.0);
    for (int index = 0; index < max(sample_count, 1); ++index) {
 // SkyAtmosphere.usf:648-651: t = tMax * (i + PixelNoise) / SampleCount, with the LUT bake
 // using the constant DEFAULT_SAMPLE_OFFSET.
        const float t = t_max * (float(index) + WHALE_MULTISCATTER_SAMPLE_OFFSET) / count;
        const float height = atmosphere_height_at(r, mu, t);
        const AtmosphereMedium medium = atmosphere_sample_medium(height);

 // The light zenith angle is evaluated at the sample point, not at the trace start.
        const vec3 position = direction * t;
        const vec3 radial = vec3(position.x, r + position.y, position.z);
        const vec3 up = radial / max(length(radial), 1.0e-6);
        const float light_cos = dot(light_direction, up);
        const vec3 transmittance_to_light = atmosphere_transmittance_analytic(height, light_cos, 16);

 // S = 1 * TransmittanceToLight * Medium.Scattering * 1/(4*PI).
        const vec3 source = transmittance_to_light * medium.scattering *
                            WHALE_MULTISCATTER_ISOTROPIC_PHASE;
        result.luminance += throughput * source * atmosphere_segment_integral(medium.extinction, dt);

 // SkyAtmosphere.usf:799-800 with MULTI_SCATTERING_POWER_SERIE == 0.
        result.optical_depth_as_1 += throughput * medium.scattering * dt;

        throughput *= exp(-medium.extinction * dt);
        if (throughput.x + throughput.y + throughput.z < 1.0e-5) {
            break;
        }
    }

 // SkyAtmosphere.usf:823-840: bounced light off the planet when the march stopped at the
 // ground. The LUT bake always sets `Ground = true`.
    if (t_ground > 0.0 && abs(t_max - t_ground) < 1.0e-4) {
        const vec3 contact = direction * t_ground;
        const vec3 contact_radial = vec3(contact.x, r + contact.y, contact.z);
        const vec3 up = normalize(contact_radial);
        const float n_dot_l = max(dot(up, light_direction), 0.0);
        const vec3 ground_transmittance = atmosphere_transmittance_analytic(0.0, n_dot_l, 16);
        result.luminance += throughput * ground_transmittance * ground_albedo * (n_dot_l / WHALE_ATMO_PI);
    }
    return result;
}

// Deterministic sphere sample standing in for the reference's `UniformSphereSamplesBuffer` (a precomputed GPU
// buffer this project does not have). The same sequence exists on the CPU side, in
// engine/renderer/src/AtmosphereMultiScatter.cpp.
vec3 atmosphere_multiscatter_sphere_sample(uint index) {
    const float u = fract(float(index) * 0.6180339887498949);
    const float v = (float(index) + 0.5) / float(WHALE_MULTISCATTER_SPHERE_SAMPLES);
    const float cos_theta = v * 2.0 - 1.0;
    const float sin_theta = sqrt(max(0.0, 1.0 - cos_theta * cos_theta));
    const float phi = 2.0 * WHALE_ATMO_PI * u;
    return vec3(sin_theta * cos(phi), cos_theta, sin_theta * sin(phi));
}

// the reference's UV mapping for the LUT: no sub-range transform is applied
// (SkyAtmosphere.usf:393-397).
vec2 atmosphere_multiscatter_lut_uv(float light_zenith_cos, float height_km) {
    const float shell = WHALE_ATMO_TOP_RADIUS_KM - WHALE_ATMO_BOTTOM_RADIUS_KM;
    return vec2(clamp(light_zenith_cos * 0.5 + 0.5, 0.0, 1.0),
                clamp((height_km - WHALE_ATMO_BOTTOM_RADIUS_KM) / shell, 0.0, 1.0));
}

// Per-sample in-scattering source term added by the sky-view march:
// `sun_illuminance * multi_scattered_luminance * Medium.Scattering * sky_ao_visibility`.
// `sky_ao_visibility` is 1 when the cloud SkyAO consumer is off.
vec3 atmosphere_multiscatter_sample(sampler2D lut, float light_zenith_cos, float height_km,
                                    float sky_ao_visibility, vec3 sun_illuminance,
                                    AtmosphereMedium medium, float multi_scattering_factor) {
    const vec3 transfer = texture(lut, atmosphere_multiscatter_lut_uv(light_zenith_cos, height_km)).rgb;
    return sun_illuminance * (transfer * medium.scattering) * multi_scattering_factor *
           max(sky_ao_visibility, 0.0);
}

#endif
