#ifndef WHALE_SKY_GLSL
#define WHALE_SKY_GLSL

#include "atmosphere.glsl"

// Environment shared by the visible sky pass and the IBL bake. The IBL bake predates the
// transmittance/sky-view LUTs and runs before a device frame exists, so it evaluates the same
// atmosphere model directly. The visible sky uses the LUTs and adds the sun disk analytically.
//
// `sun_color` is the RGB sun illuminance in the same units as Atmosphere::sky_illuminance()
// (radiance is linear in it), not a tinted display colour.
vec3 procedural_sky(vec3 dir, vec3 sun_dir, vec3 sun_color, float intensity) {
    const vec3 sun = normalize(sun_dir);
    const vec3 illuminance = max(sun_color, vec3(0.0)) * max(intensity, 0.0);
    // Camera is 2 m above the ground for the baked environment.
    const float camera_height_km = 0.002;
    vec3 color = atmosphere_sky_raymarch(dir, sun, illuminance, camera_height_km, 16);
    color += atmosphere_sun_disk_analytic(dir, sun, illuminance, camera_height_km);
    return max(color, vec3(0.0));
}

vec3 cube_face_direction(uint face, vec2 uv) {
    vec2 p = uv * 2.0 - 1.0;
    if (face == 0u) {
        return vec3(1.0, -p.y, -p.x);
    }
    if (face == 1u) {
        return vec3(-1.0, -p.y, p.x);
    }
    if (face == 2u) {
        return vec3(p.x, 1.0, p.y);
    }
    if (face == 3u) {
        return vec3(p.x, -1.0, -p.y);
    }
    if (face == 4u) {
        return vec3(p.x, -p.y, 1.0);
    }
    return vec3(-p.x, -p.y, -1.0);
}

#endif
