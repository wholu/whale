// Shared GPU particle declarations. The C++ mirror is
// engine/ember/include/whale/ember/GpuParticle.h; every field, constant, and
// integer mix step must stay byte-identical.

#ifndef WHALE_PARTICLES_COMMON_GLSL
#define WHALE_PARTICLES_COMMON_GLSL

#define WHALE_PARTICLE_CURVE_SAMPLES 32u
#define WHALE_PARTICLE_MAX_EMITTERS 8u
#define WHALE_PARTICLE_WORKGROUP 64u

#define WHALE_RENDER_SPRITE 0u
#define WHALE_RENDER_MESH 1u
#define WHALE_RENDER_RIBBON 2u
#define WHALE_RENDER_LIGHT 3u

#define WHALE_COLLISION_NONE 0u
#define WHALE_COLLISION_PLANE_KILL 1u
#define WHALE_COLLISION_PLANE_BOUNCE 2u
#define WHALE_COLLISION_DEPTH_KILL 3u
#define WHALE_COLLISION_DEPTH_BOUNCE 4u
#define WHALE_COLLISION_SDF_PLANE 5u
#define WHALE_COLLISION_SDF_BOX 6u
#define WHALE_COLLISION_SDF_MESH 7u

struct EmitterDesc {
    mat4 transform;

    float rate_min;
    float rate_max;
    float duration;
    float start_delay;

    float lifetime_min;
    float lifetime_max;
    float speed_min;
    float speed_max;

    float size_min;
    float size_max;
    float rotation_min;
    float rotation_max;

    float angular_min;
    float angular_max;
    float gravity_x;
    float gravity_y;

    float gravity_z;
    float drag;
    float direction_x;
    float direction_y;

    float direction_z;
    float extents_x;
    float extents_y;
    float extents_z;

    float radius;
    float cone_deg;
    float spread_deg;
    float tint_r;

    float tint_g;
    float tint_b;
    float tint_a;
    float cull_distance;

    float plane_y;
    float restitution;
    float friction;
    float looping_word;  // CPU packs the looping bit here (bit 0)
    float flow_strength; // curl-noise force magnitude, 0 disables the field
    float flow_scale;    // metres per noise feature for the flow field
    float lit_weight;
    float light_intensity;

    float trail_width;
    float soft_distance;
    float priority;
    float emissive;

    uint max_particles;
    uint collision_mode;
    uint sort_mode;
    uint render_kind;

    uint light_budget;
    uint flags;
    uint shape;
    uint seed_lo;

    uint seed_hi;
    uint id;
    uint first_slot;
    uint emit_active;

    uint burst_count;
    uint pad1[3];

    float bursts[40];
    float size_lut[32];
    float color_lut[128];
};

struct Particle {
    vec4 position_age;
    vec4 velocity_life;
    vec4 color;
    vec4 params;
    uvec4 ids;
};

struct FrameUniforms {
    mat4 view;
    mat4 projection;
    vec4 camera;
    vec4 screen;
    vec4 near_far;
    vec4 misc;
    vec4 sun;
};

struct SortPair {
    uint key;
    uint index;
};

struct DrawArgs {
    uvec4 sprite;
    uvec4 mesh;
    uvec4 ribbon;
    uvec4 light;
};

struct Counters {
    uint alive;
    uint sprite;
    uint mesh;
    uint ribbon;
    uint light;
    uint killed;
    uint dropped;
    uint pad2;
};

uint whale_pcg_mix(uint value) {
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    value *= 0x846ca68bu;
    value ^= value >> 16u;
    return value;
}

uint whale_rng_seed(uint seed_lo, uint seed_hi, uint serial) {
    uint mixed = seed_lo ^ whale_pcg_mix(seed_hi ^ whale_pcg_mix(serial * 2u + 1u));
    uint state = whale_pcg_mix(mixed);
    return state == 0u ? 0x9e3779b9u : state;
}

uint whale_rng_next(inout uint state) {
    state = state * 1664525u + 1013904223u;
    return whale_pcg_mix(state);
}

float whale_rng_f32(inout uint state) {
    return float(whale_rng_next(state) >> 8u) * (1.0 / 16777216.0);
}

float whale_rng_range(inout uint state, float lo, float hi) {
    if (!(hi > lo)) {
        return lo;
    }
    return lo + (hi - lo) * whale_rng_f32(state);
}

vec3 whale_safe_normalize(vec3 value, vec3 fallback) {
    float squared = dot(value, value);
    return squared > 1.0e-6 ? value * inversesqrt(squared) : fallback;
}

void whale_basis(vec3 axis, out vec3 tangent, out vec3 bitangent) {
    vec3 normalized = whale_safe_normalize(axis, vec3(0.0, 1.0, 0.0));
    vec3 reference = abs(normalized.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    tangent = whale_safe_normalize(cross(reference, normalized), vec3(1.0, 0.0, 0.0));
    bitangent = cross(normalized, tangent);
}

vec3 whale_rng_unit_vector(inout uint state) {
    float z = 2.0 * whale_rng_f32(state) - 1.0;
    float azimuth = 6.28318530718 * whale_rng_f32(state);
    float radius = sqrt(max(0.0, 1.0 - z * z));
    return vec3(radius * cos(azimuth), radius * sin(azimuth), z);
}

vec3 whale_rng_sphere(inout uint state) {
    for (uint attempt = 0u; attempt < 64u; ++attempt) {
        vec3 candidate = vec3(2.0 * whale_rng_f32(state) - 1.0, 2.0 * whale_rng_f32(state) - 1.0,
                              2.0 * whale_rng_f32(state) - 1.0);
        if (dot(candidate, candidate) <= 1.0) {
            return candidate;
        }
    }
    return vec3(0.0);
}

vec3 whale_rng_hemisphere(inout uint state, vec3 axis) {
    vec3 normalized = whale_safe_normalize(axis, vec3(0.0, 1.0, 0.0));
    vec3 point = whale_rng_sphere(state);
    return dot(point, normalized) < 0.0 ? -point : point;
}

vec3 whale_rng_box(inout uint state, vec3 extents) {
    return vec3(whale_rng_range(state, -extents.x, extents.x),
                whale_rng_range(state, -extents.y, extents.y),
                whale_rng_range(state, -extents.z, extents.z));
}

vec3 whale_rng_disc(inout uint state, vec3 normal, float radius) {
    vec3 tangent;
    vec3 bitangent;
    whale_basis(normal, tangent, bitangent);
    float distance = radius * sqrt(whale_rng_f32(state));
    float angle = 6.28318530718 * whale_rng_f32(state);
    return tangent * (distance * cos(angle)) + bitangent * (distance * sin(angle));
}

vec3 whale_rng_cone(inout uint state, vec3 axis, float half_angle) {
    vec3 tangent;
    vec3 bitangent;
    vec3 normalized = whale_safe_normalize(axis, vec3(0.0, 1.0, 0.0));
    whale_basis(axis, tangent, bitangent);
    float cos_max = cos(clamp(half_angle, 0.0, 3.14159265359));
    float cos_theta = 1.0 - whale_rng_f32(state) * (1.0 - cos_max);
    float sin_theta = sqrt(max(0.0, 1.0 - cos_theta * cos_theta));
    float phi = 6.28318530718 * whale_rng_f32(state);
    return normalized * cos_theta + tangent * (sin_theta * cos(phi)) +
           bitangent * (sin_theta * sin(phi));
}

float whale_lut(const float lut[32], float time) {
    float scaled = clamp(time, 0.0, 1.0) * 31.0;
    uint index = uint(scaled);
    uint next = min(index + 1u, 31u);
    float local = scaled - float(index);
    return mix(lut[index], lut[next], local);
}

vec4 whale_color_lut(const float lut[128], float time) {
    float scaled = clamp(time, 0.0, 1.0) * 31.0;
    uint index = uint(scaled);
    uint next = min(index + 1u, 31u);
    float local = scaled - float(index);
    return mix(vec4(lut[index * 4u + 0u], lut[index * 4u + 1u], lut[index * 4u + 2u],
                    lut[index * 4u + 3u]),
               vec4(lut[next * 4u + 0u], lut[next * 4u + 1u], lut[next * 4u + 2u],
                    lut[next * 4u + 3u]),
               local);
}

uint whale_depth_key(float distance) {
    if (!(distance > 0.0) || distance != distance) {
        distance = 0.0;
    }
    return 0xFFFFFFFFu - floatBitsToUint(distance);
}

float whale_linear_depth(float depth, float near_plane, float far_plane) {
    float ndc = depth * 2.0 - 1.0;
    return 2.0 * near_plane * far_plane / (far_plane + near_plane - ndc * (far_plane - near_plane));
}

#endif
