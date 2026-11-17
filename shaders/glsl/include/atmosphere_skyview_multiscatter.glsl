#ifndef WHALE_ATMOSPHERE_SKYVIEW_MULTISCATTER_GLSL
#define WHALE_ATMOSPHERE_SKYVIEW_MULTISCATTER_GLSL

// Sky-view march with the reference's multiple-scattering term and the per-sample cloud SkyAO consumer.
//
// Mirrors the `MULTISCATTERSING_APPROX_SAMPLING_ENABLED` + `SAMPLE_CLOUD_SKYAO` branch of
// `IntegrateSingleScatteredLuminance`

//
// MultiScatteredLuminance0 = GetMultipleScattering(P, Light0ZenithCosAngle); // LUT sample
// MultiScatteredLuminance0 *= GetCloudVolumetricShadow(ShadowP0, ...); // per sample!
// S = ExposedLight0Illuminance * (PlanetShadow * TransmittanceToLight * PhaseTimesScattering
// + MultiScatteredLuminance0 * Medium.Scattering);
// L += Throughput * (S - S * SampleTransmittance) / max(Extinction, 1e-9);
//
// This project's atmosphere keeps its own single-scattering accumulation untouched: the term
// below is *added* to it, so a disabled lane leaves the pre-lane radiance bit-identical.
//
// The consumer samples the map at the atmosphere sample's own position (the reference's `ShadowP0`), and
// the march therefore needs the camera position in metres to build that world point. the reference gets it
// from `GetTranslatedCameraPlanetPos()` because its SkyView LUT is also rebuilt per view.
#include "atmosphere_multiscatter.glsl"
#include "cloud_sky_ao.glsl"

// March used by the per-frame sky-view LUT bake.
//
// Compared with `atmosphere_sky_raymarch_lut`, this adds, per sample:
// * the multiple-scattering in-scattering term, sampled from the baked LUT, and
// * the cloud SkyAO visibility, evaluated at the sample's world position.
//
// `camera_position_m` is the camera height above the ground in *metres*; the march works in the
// planet-centred referential that `atmosphere_sky_raymarch_lut` already uses, so the sample
// position handed to the SkyAO receiver is
// `vec3(dir.x * t, r - WHALE_ATMO_BOTTOM_RADIUS_KM + dir.y * t, dir.z * t) + camera_position_m * up`,
// which is exactly "the camera's ground point, advanced t along the view ray".
vec3 atmosphere_skyview_raymarch_multiscatter(
    sampler2D transmittance_lut, sampler2D multiscatter_lut, vec3 world_dir, vec3 sun_dir,
    vec3 sun_illuminance, float camera_height_km, int steps, float multi_scattering_factor,
    bool sky_ao_enabled, vec3 camera_position_m) {
    const vec3 dir = normalize(world_dir);
    const float r = WHALE_ATMO_BOTTOM_RADIUS_KM + max(camera_height_km, 0.0);
    float distance = atmosphere_distance_to_top(r, dir.y);
    if (distance <= 0.0) {
        return vec3(0.0);
    }
    if (dir.y < 0.0) {
        const float ground = atmosphere_ray_sphere_nearest(vec3(0.0, r, 0.0), dir,
                                                           WHALE_ATMO_BOTTOM_RADIUS_KM);
        if (ground > 0.0) {
            distance = min(distance, ground);
        }
    }

    const float cos_sun = dot(dir, sun_dir);
    const float phase_rayleigh = atmosphere_rayleigh_phase(cos_sun);
    const float phase_mie =
        atmosphere_mie_phase(WHALE_ATMO_MIE_PHASE_G, cos_sun);
    const int sample_count = max(steps, 1);

    vec3 scatter = vec3(0.0);
    vec3 view_transmittance = vec3(1.0);
    float previous = 0.0;
    for (int index = 0; index < sample_count; ++index) {
        const float u = float(index + 1) / float(sample_count);
        const float t = distance * u * u;
        const float dt = t - previous;
        const float mid = 0.5 * (previous + t);
        previous = t;

        const float sample_height = atmosphere_height_at(r, dir.y, mid);
        const AtmosphereMedium medium = atmosphere_sample_medium(sample_height);
        const vec3 up = normalize(vec3(dir.x * mid, r + dir.y * mid, dir.z * mid));
        const float sun_mu = dot(up, sun_dir);
        const vec3 sun_transmittance =
            atmosphere_sample_transmittance_lut(transmittance_lut, sample_height, sun_mu);
        const vec3 phase = medium.rayleigh * phase_rayleigh + medium.mie * phase_mie;
        scatter += view_transmittance * phase * sun_transmittance * sun_illuminance * dt;

 // SkyAtmosphere.usf:766-767: the SkyAO sample point is the atmosphere sample itself, in
 // the camera's ground referential. The march runs in the planet-centred kilometres of
 // `atmosphere_sky_raymarch_lut`, so the sample is expressed in metres above the ground:
 // the radial part is the radius minus the planet, the horizontal part is the ray's travel,
 // and the camera's world position offsets the whole thing.
        float sky_ao_visibility = 1.0;
        if (sky_ao_enabled) {
            const vec3 sky_ao_position =
                camera_position_m +
                vec3(dir.x * mid, (r - WHALE_ATMO_BOTTOM_RADIUS_KM) + dir.y * mid,
                     dir.z * mid) * 1000.0;
            sky_ao_visibility = sample_cloud_sky_ao(sky_ao_position);
        }

 // The multiple-scattering source term for this sample, already carrying the SkyAO
 // visibility (SkyAtmosphere.usf:747 and 752-755).
        const vec3 multiscatter_source = atmosphere_multiscatter_sample(
            multiscatter_lut, sun_mu, sample_height, sky_ao_visibility, sun_illuminance, medium,
            multi_scattering_factor);
        scatter += view_transmittance * multiscatter_source *
                   atmosphere_segment_integral(medium.extinction, dt);

        view_transmittance *= exp(-medium.extinction * dt);
        if (view_transmittance.x + view_transmittance.y + view_transmittance.z < 1.0e-5) {
            break;
        }
    }
    return scatter;
}

#endif
