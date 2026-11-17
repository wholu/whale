#ifndef WHALE_PARTICLE_FLOW_GLSL
#define WHALE_PARTICLE_FLOW_GLSL

// Divergence-free curl-noise flow field for GPU particles (the Bridson construction: the curl of a
// smooth vector potential is incompressible, so particles advect through vortices instead of
// piling into attractors). The potential is three decorrelated value-noise fields evaluated per
// channel; the curl comes from central differences, which keeps the field C1-continuous enough for
// particle advection at the step sizes the sim uses.
//
// Deterministic per (position, seed): no frame state, no textures. `time` scrolls the potential
// for evolving turbulence.

#include "noise.glsl"

vec3 particle_flow_potential(vec3 p, float seed) {
    return vec3(noise_value3(p, seed + 11.0), noise_value3(p, seed + 23.0),
                noise_value3(p, seed + 37.0));
}

vec3 particle_curl_noise(vec3 position, float time, float scale, float seed) {
    const vec3 x = position * scale + vec3(0.0, 0.0, time * 0.35);
    const float e = 0.45; // finite-difference step in noise units

    const vec3 dx = vec3(e, 0.0, 0.0);
    const vec3 dy = vec3(0.0, e, 0.0);
    const vec3 dz = vec3(0.0, 0.0, e);

    // Central differences of the three potential channels.
    const vec3 psi_x1 = particle_flow_potential(x + dx, seed);
    const vec3 psi_x0 = particle_flow_potential(x - dx, seed);
    const vec3 psi_y1 = particle_flow_potential(x + dy, seed);
    const vec3 psi_y0 = particle_flow_potential(x - dy, seed);
    const vec3 psi_z1 = particle_flow_potential(x + dz, seed);
    const vec3 psi_z0 = particle_flow_potential(x - dz, seed);

    const float inv = 1.0 / (2.0 * e);
    const vec3 d_psi1 = vec3(psi_x1.x - psi_x0.x, psi_y1.x - psi_y0.x, psi_z1.x - psi_z0.x);
    const vec3 d_psi2 = vec3(psi_x1.y - psi_x0.y, psi_y1.y - psi_y0.y, psi_z1.y - psi_z0.y);
    const vec3 d_psi3 = vec3(psi_x1.z - psi_x0.z, psi_y1.z - psi_y0.z, psi_z1.z - psi_z0.z);

    // curl(psi) = (dPsi3/dy - dPsi2/dz, dPsi1/dz - dPsi3/dx, dPsi2/dx - dPsi1/dy)
    return vec3(d_psi3.y - d_psi2.z, d_psi1.z - d_psi3.x, d_psi2.x - d_psi1.y) * inv;
}

#endif
