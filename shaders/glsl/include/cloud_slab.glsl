#ifndef WHALE_CLOUD_SLAB_GLSL
#define WHALE_CLOUD_SLAB_GLSL

// Volumetric cloud slab for the landscape demo: a single cloud layer between two altitudes whose
// density comes from a scrolling 2D fBm field shaped by a vertical profile. The sky pass marches
// it per pixel; terrain and water evaluate a short sun-ray march for cloud shadows. Everything is
// ALU noise (include/noise.glsl) — no textures, no frame state, pure function of
// (position, sun, time, parameters).
//
// The shape/coverage/sharpness trade-offs follow the standard cloud-slab recipe: a low-frequency
// coverage field decides where clouds exist at all, a mid-frequency shape field breaks the edges
// into billows, and the vertical profile keeps density in the middle of the slab so edges thin
// out instead of slicing flat.

#include "noise.glsl"

// Slab bounds (metres above the terrain datum) and look parameters. The demo camera never
// reaches the slab, so the bounds are constants rather than push data.
const float CLOUD_SLAB_BASE = 1300.0;
const float CLOUD_SLAB_TOP = 1900.0;
const float CLOUD_SLAB_SCALE = 0.00075;   // world metres -> first octave noise units
const float CLOUD_WIND_SPEED = 9.0;      // metres per second along the wind direction
const float CLOUD_COVERAGE = 0.60;       // 0 clear sky, 1 overcast
const float CLOUD_DETAIL = 0.45;         // secondary-fbm strength on the edges
const vec2 CLOUD_WIND_DIR = vec2(0.86, 0.5);

// Cloud density at a world-space point, 0..~1. Two octaves of 2D fBm scrolled by the wind give
// the coverage+shape pair; the vertical profile thins the slab at its base and top.
float cloud_slab_density(vec3 position, float time, float coverage, float view_distance) {
    const float height = position.y;
    if (height < CLOUD_SLAB_BASE || height > CLOUD_SLAB_TOP) {
        return 0.0;
    }
    const vec2 sample_xy = position.xz * CLOUD_SLAB_SCALE +
                           CLOUD_WIND_DIR * (time * CLOUD_WIND_SPEED * CLOUD_SLAB_SCALE);
    const float shape = noise_fbm2(sample_xy, 71.0, 3, 0.5, 2.13);
    // The edge-detail octave fades with the distance the ray has already marched: past a few
    // kilometres the per-step sample spacing exceeds the detail wavelength and the octave would
    // alias into vertical streaks.
    const float detail_strength = CLOUD_DETAIL * exp(-view_distance * 0.00012);
    const float detail = noise_fbm2(sample_xy * 3.7, 97.0, 2, 0.5, 2.0);
    const float field = shape + (detail - 0.5) * detail_strength;

    // Coverage remap: field below the threshold is clear sky, above it ramps into density.
    const float threshold = mix(0.9, -0.4, clamp(coverage, 0.0, 1.0));
    const float body = smoothstep(threshold, threshold + 0.45, field);

    // Vertical profile: bell peaking a third into the slab, so tops are puffy and bases flat.
    const float slab = (height - CLOUD_SLAB_BASE) / (CLOUD_SLAB_TOP - CLOUD_SLAB_BASE);
    const float profile = smoothstep(0.0, 0.32, slab) * (1.0 - smoothstep(0.62, 1.0, slab));
    return clamp(body * profile * 1.35, 0.0, 1.0);
}

// Transmittance of the cloud slab along the sun ray from a world-space point: a short 4-step
// march through the layer with Beer's law. This is the cloud shadow factor terrain and water
// multiply into their direct light (1 = unshadowed).
float cloud_slab_shadow(vec3 position, vec3 sun_direction, float time, float coverage) {
    if (sun_direction.y <= 0.02) {
        return 1.0; // sun at or below the horizon: the slab scatter cannot darken it further
    }
    // Distance along the sun ray from the point to the slab top; below-base points climb the
    // whole slab, inside points only march the remainder.
    const float travel =
        (CLOUD_SLAB_TOP - clamp(position.y, CLOUD_SLAB_BASE, CLOUD_SLAB_TOP)) / sun_direction.y;
    if (travel <= 0.0) {
        return 1.0;
    }
    float optical = 0.0;
    for (int step = 1; step <= 4; ++step) {
        const float t = travel * (float(step) - 0.5) / 4.0;
        const vec3 sample_position = position + sun_direction * t;
        const float density = cloud_slab_density(sample_position, time, coverage, t);
        optical += density * (travel / 4.0) * 0.0012;
    }
    // Beer with a softened knee: heavy slab coverage still leaks a little ambient through.
    return max(exp(-optical), 0.12);
}

// One raymarch sample's contribution: scattering toward the eye with a Henyey-Greenstein phase
// (the silver-lining term) times the sample's sun transmittance.
vec3 cloud_slab_scatter(float density, float sun_transmittance, float phase, vec3 sun_color,
                        vec3 ambient) {
    const float beer = exp(-density * 0.9);
    const float powder = 1.0 - exp(-density * 2.4);
    const vec3 lit = sun_color * sun_transmittance * phase * 1.35 + ambient * 0.55;
    return lit * beer * powder * density;
}

#endif
