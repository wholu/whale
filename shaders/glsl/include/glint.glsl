#ifndef WHALE_GLINT_GLSL
#define WHALE_GLINT_GLSL

// Glint probe helpers shared by the probe update shaders and the deferred lighting pass.
// Clean-room implementation of the DDGI concepts documented in docs/glint.md:
//   * octahedral irradiance with a replication border,
//   * depth moments (mean, mean squared) and a Chebyshev visibility bound,
//   * trilinear probe interpolation with normal weighting and weight crush,
//   * deterministic per-probe ray sequences.
//
// The callers declare the std140 GlintVolume block themselves because the probe shaders bind it
// at set 0 and deferred.lighting binds it at set 6.

#include "octahedral.glsl"

const float GLINT_PI = 3.14159265358979323846;
const uint GLINT_IRRADIANCE_TEXELS = 8u;
const uint GLINT_DEPTH_TEXELS = 8u;
const uint GLINT_BORDER = 1u;
const uint GLINT_IRRADIANCE_STRIDE = GLINT_IRRADIANCE_TEXELS + 2u * GLINT_BORDER;
// Matches kGlintWorldRejectRatio / kGlintWorldRejectAlpha in Glint.h.
const float GLINT_WORLD_REJECT_RATIO = 0.5;
const float GLINT_WORLD_REJECT_ALPHA = 0.75;

uint glint_hash_u32(uint value) {
    value ^= value >> 16u;
    value *= 0x7FEB352Du;
    value ^= value >> 15u;
    value *= 0x846CA68Bu;
    value ^= value >> 16u;
    return value;
}

uint glint_ray_seed(uint probe_index, uint ray_index, uint frame_index, uint seed) {
    uint h = seed ^ 0x9E3779B9u;
    h = glint_hash_u32(h ^ (probe_index * 0x85EBCA6Bu));
    h = glint_hash_u32(h ^ (ray_index * 0xC2B2AE35u));
    h = glint_hash_u32(h ^ (frame_index * 0x27D4EB2Fu));
    return h;
}

float glint_radical_inverse(uint bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

// Uniform sphere direction. The per-probe rotation decorrelates neighbouring probes; the frame
// term rotates the sequence so temporal accumulation converges. Deterministic for a given
// (probe, ray, frame, seed) tuple.
vec3 glint_ray_direction(uint probe_index, uint ray_index, uint frame_index, uint seed) {
    uint probe_seed = glint_hash_u32(seed ^ (probe_index * 0x9E3779B9u));
    float rotation_x = float(probe_seed & 0xFFFFu) / 65536.0;
    float rotation_y = float((probe_seed >> 16u) & 0xFFFFu) / 65536.0;
    float base = glint_radical_inverse(ray_index);
    float strat_x = fract(float(ray_index) / 8.0 + rotation_x);
    float strat_y = fract(base + rotation_y + float(frame_index & 7u) * 0.125);
    float z = 1.0 - 2.0 * strat_x;
    float radius = sqrt(max(0.0, 1.0 - z * z));
    float phi = 2.0 * GLINT_PI * strat_y;
    return vec3(radius * cos(phi), radius * sin(phi), z);
}

// Octahedral texel coordinate in [0, texels) for a direction.
vec2 glint_octahedral_texel_f(vec3 direction, uint texels) {
    vec2 encoded = octahedral_encode(direction);
    return clamp(encoded * float(texels), vec2(0.0), vec2(float(texels) - 1.0e-4));
}

vec3 glint_octahedral_texel_direction(uint x, uint y, uint texels) {
    vec2 uv = (vec2(float(x), float(y)) + 0.5) / float(texels);
    return octahedral_decode(uv);
}

float glint_chebyshev(float mean, float mean_squared, float distance) {
    if (mean <= 0.0) {
        return 1.0;
    }
    if (distance <= mean) {
        return 1.0;
    }
    float variance = max(mean_squared - mean * mean, 0.0);
    float delta = distance - mean;
    float visibility = variance / (variance + delta * delta + 1.0e-6);
    return max(visibility * visibility * visibility, 0.05);
}

float glint_probe_normal_weight(vec3 pixel_to_probe, vec3 normal) {
    float length_sq = dot(pixel_to_probe, pixel_to_probe);
    if (length_sq <= 1.0e-12) {
        return 1.0;
    }
    float cosine = dot(pixel_to_probe, normal) / sqrt(length_sq);
    float wrap = (cosine + 1.0) * 0.5;
    return wrap * wrap + 0.2;
}

float glint_weight_crush(float weight) {
    if (weight < 0.2) {
        return weight * weight * weight / 0.04;
    }
    return weight;
}

float glint_hysteresis_alpha(float base_hysteresis, float previous, float current) {
    float change = abs(current - previous) / (abs(current) + abs(previous) + 1.0e-4);
    float alpha = (1.0 - clamp(base_hysteresis, 0.0, 0.95)) * (1.0 + 4.0 * change);
    return clamp(alpha, 0.02, 1.0);
}

// Blend factor between the IBL diffuse ambient and the probe diffuse ambient.
//
// Radiometric contract: the probe irradiance atlas stores E/pi (cosine-weighted average incoming
// radiance), exactly like the R1 IBL irradiance cube. A pixel therefore computes BOTH terms with
// the same expression `albedo * kD * E/pi * ao`, and mixes them:
//
//   ambient_diffuse = mix(ibl_diffuse, probe_diffuse, coverage)
//
// The probe term never adds to the IBL term. `coverage` is 0 outside the volume, 0 when no probe
// is valid, and 1 when eight traced probes surround the point with healthy visibility support.
float glint_field_coverage(float valid_fraction, float edge_fade, float visibility_support,
                           float full_support) {
    float confidence = clamp(visibility_support / max(full_support, 1.0e-4), 0.0, 1.0);
    return clamp(valid_fraction, 0.0, 1.0) * clamp(edge_fade, 0.0, 1.0) * confidence;
}

// Side/top fade of the probe volume. The bottom face sits on the ground plane and is not faded,
// because the grid is authored to include the floor.
float glint_edge_fade(vec3 local, float fade_distance) {
    float edge_distance = min(min(local.x, 1.0 - local.x), min(local.z, 1.0 - local.z));
    edge_distance = min(edge_distance, 1.0 - local.y);
    float span = max(fade_distance, 1.0e-4);
    return smoothstep(0.0, span, edge_distance);
}

// A single traced ray's radiance is clamped before it reaches the atlas. The sky cube contains
// the analytic sun disk, and one ray landing inside a ~0.5 degree cone would otherwise dominate
// an 8x8 probe texel (fireflies and clipped highlights).
vec3 glint_clamp_ray_radiance(vec3 radiance, float limit) {
    return clamp(radiance, vec3(0.0), vec3(max(limit, 0.0)));
}

// Manual bilinear fetch of one probe tile. `base` is the tile origin (the first border texel) and
// `stride` includes both borders, so taps near an octahedral seam read the replicated border.
vec4 glint_sample_tile(sampler2D atlas, ivec2 base, int stride, int texels, vec3 direction) {
    vec2 encoded = octahedral_encode(direction);
    vec2 position = encoded * float(texels) - 0.5;
    vec2 texel = floor(position);
    vec2 fraction = position - texel;
    int x0 = int(texel.x);
    int y0 = int(texel.y);
    // Virtual texel coordinates run from -1 (left/top border) to texels (right/bottom border).
    ivec2 lo = base + ivec2(1 + x0, 1 + y0);
    ivec2 hi = base + ivec2(2 + x0, 2 + y0);
    lo = clamp(lo, base, base + ivec2(stride - 1));
    hi = clamp(hi, base, base + ivec2(stride - 1));
    vec4 c00 = texelFetch(atlas, lo, 0);
    vec4 c10 = texelFetch(atlas, ivec2(hi.x, lo.y), 0);
    vec4 c01 = texelFetch(atlas, ivec2(lo.x, hi.y), 0);
    vec4 c11 = texelFetch(atlas, hi, 0);
    vec4 top = mix(c00, c10, fraction.x);
    vec4 bottom = mix(c01, c11, fraction.x);
    return mix(top, bottom, fraction.y);
}

// Trilinear weight of one corner. The caller loops the eight corners and clamps the coordinates.
float glint_trilinear_weight(vec3 alpha, uvec3 offset) {
    vec3 w = mix(vec3(1.0) - alpha, alpha, vec3(offset));
    return w.x * w.y * w.z;
}

// World-scale residency: a probe's atlas tile is the cell plus the camera anchor rotation modulo
// the grid. With rotation (0,0,0) this is exactly the fixed R12 local index, so the fixed path is
// unchanged. See docs/glint-world.md.
uvec3 glint_probe_slot(uvec3 local, uvec3 dims, uvec3 rotation) {
    return (local + rotation) % max(dims, uvec3(1u));
}

uint glint_slot_linear(uvec3 slot, uvec3 dims) {
    return (slot.z * dims.y + slot.y) * dims.x + slot.x;
}

// 24-bit tag of the absolute world cell occupying a tile. Stored in the probe state so an update
// can tell that the tile was reused by a different cell after a snap; the tag is a hint, and a
// collision only delays one boundary tile's history reset.
float glint_cell_tag(uvec3 local, uvec4 anchors) {
    uint x = anchors.x + local.x;
    uint y = anchors.y + local.y;
    uint z = anchors.z + local.z;
    uint h = x * 73856093u ^ y * 19349663u ^ z * 83492791u;
    h ^= h >> 13u;
    h *= 0x85EBCA6Bu;
    h ^= h >> 16u;
    return float(h & 0x7FFFFFu) + 1.0;
}

// Coarse far-field sun lobe. Sky is the caller's sky sample (IBL cube or the uniform test
// ambient); these helpers return only the sun lobe, so "sky + far field" never double-counts the
// sky.
//
// The lobe is a cosine-shaped approximation, not a sun disc. The irradiance form is the E/pi
// term a Lambertian surface facing `direction` receives. The radiance form is what a trace ray
// stores, scaled by 3/2 so that the probe update's cosine-weighted average of the lobe reproduces
// the same irradiance for a probe facing the sun. The angular shape still differs from a true sun
// convolution; docs/glint-world.md states that limit.
vec3 glint_far_field_irradiance(vec3 direction, vec3 light_direction, vec3 light_color,
                                float visibility, float weight) {
    float cosine = max(dot(normalize(direction), normalize(light_direction)), 0.0);
    return light_color * (cosine / GLINT_PI * max(visibility, 0.0) * clamp(weight, 0.0, 1.0));
}

vec3 glint_far_field_radiance(vec3 direction, vec3 light_direction, vec3 light_color,
                              float visibility, float weight) {
    return 1.5 * glint_far_field_irradiance(direction, light_direction, light_color, visibility,
                                            weight);
}

// Distance at which a ray leaves the local volume. Returns `max_distance` for a ray that starts
// outside the volume.
float glint_volume_exit(vec3 volume_origin, vec3 volume_extent, vec3 ray_origin, vec3 direction,
                        float max_distance) {
    vec3 volume_max = volume_origin + volume_extent;
    if (any(lessThan(ray_origin, volume_origin)) || any(greaterThan(ray_origin, volume_max))) {
        return max_distance;
    }
    float distance = max_distance;
    for (int axis = 0; axis < 3; ++axis) {
        if (abs(direction[axis]) < 1.0e-7) {
            continue;
        }
        float limit = direction[axis] > 0.0 ? (volume_max[axis] - ray_origin[axis]) / direction[axis]
                                            : (volume_origin[axis] - ray_origin[axis]) /
                                                  direction[axis];
        distance = min(distance, limit);
    }
    return max(distance, 0.0);
}

// Temporal alpha with a bounded retained history. A resident change (a tile that now belongs to a
// different world cell) rejects history outright; a large relative change rejects it partially.
float glint_world_alpha(float base_hysteresis, float age, float previous, float current,
                        bool resident_changed, float max_history, float reject_ratio,
                        float reject_alpha) {
    if (resident_changed) {
        return 1.0;
    }
    float ceiling = clamp(max_history, 0.0, 0.99);
    float clamped_age = clamp(age, 0.0, 8.0);
    float hysteresis = clamp(base_hysteresis, 0.0, ceiling);
    float alpha = max(1.0 / (1.0 + clamped_age), 1.0 - hysteresis);
    float change = abs(current - previous) / (abs(previous) + abs(current) + 1.0e-4);
    if (change > reject_ratio) {
        alpha = max(alpha, reject_alpha);
    }
    return clamp(alpha, 1.0 - ceiling, 1.0);
}

#endif
