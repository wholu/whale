#ifndef WHALE_SKY_GRADIENT_GLSL
#define WHALE_SKY_GRADIENT_GLSL

// Analytic single-scatter-shaped sky: a Rayleigh-ish zenith-to-horizon gradient, a forward-scatter
// glow and a sun disk. Deterministic, texture-free, one function shared by the landscape sky pass
// and the water reflection so the mirror always matches the sky actually above the surface.
//
// The sun disk is an art-sized ~2 degrees across (the physical 0.27 degrees reads too small at
// demo scales); the glow exponent shapes the halo. Values pair with the pass clear palette so a
// pixel the sky does not cover still lands near the horizon colour.

vec3 sky_gradient(vec3 direction, vec3 sun_direction, vec3 sun_color) {
    const float elevation = direction.y;

    // Rayleigh-ish body: deep blue overhead, pale at the horizon, dim haze below it (visible only
    // through reflections when a wave tilts the mirrored ray under the plane).
    const float horizon = exp(-max(elevation, 0.0) * 3.5);
    const vec3 zenith = vec3(0.20, 0.36, 0.62);
    const vec3 horizon_color = vec3(0.74, 0.82, 0.92);
    const vec3 below = vec3(0.16, 0.22, 0.28);
    vec3 sky = mix(zenith, horizon_color, horizon);
    sky = mix(sky, below, smoothstep(0.0, -0.12, elevation));

    // Forward-scatter glow around the sun, then the disk.
    const float cos_angle = dot(normalize(direction), normalize(sun_direction));
    sky += sun_color * pow(max(cos_angle, 0.0), 8.0) * 0.18;
    sky += sun_color * smoothstep(0.9993, 0.9997, cos_angle) * 12.0;
    return sky;
}

#endif
