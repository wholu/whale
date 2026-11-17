#ifndef WHALE_IES_PROFILE_GLSL
#define WHALE_IES_PROFILE_GLSL

// IES LM-63 profile sampling for the Lux lighting pass.
//
// The atlas is one 512x512 RGBA16F 2D texture with 4x4 cells of 128x128 texels. Texture x is the
// vertical angle fraction and texture y the horizontal angle fraction. Profile texels occupy
// 2..125 in each cell axis; the two-texel border replicates the edge so linear filtering cannot
// cross into a neighbouring cell.
//
// `slot` is the 1-based atlas slot carried in ClusterLight.spot.w. Zero means "no profile" and
// leaves the light untouched. The CPU twin is ies::profile_uv() plus ies::sample_atlas().

layout(set = 0, binding = 5) uniform sampler2D ies_atlas;

const float WHALE_IES_PI = 3.14159265358979323846;
const float WHALE_IES_CELLS_X = 4.0;
const float WHALE_IES_CELL_SIZE = 128.0;
const float WHALE_IES_ATLAS_SIZE = 512.0;
const float WHALE_IES_INSET = 2.0;
const float WHALE_IES_SPAN = 123.0; // centre-to-centre distance of the 124 profile texels
const float WHALE_IES_CAPACITY = 16.0;

vec3 ies_profile_tangent(vec3 axis) {
    vec3 reference = abs(axis.y) < 0.999 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    return normalize(cross(reference, axis));
}

// `world_position` is the receiver, `light_position` the luminaire, `travel_axis` the direction
// the light emits along (the spot cone axis, or world down for an oriented point-light profile).
float ies_profile_multiplier(vec3 world_position, vec3 light_position, vec3 travel_axis, float slot) {
    if (slot < 0.5) {
        return 1.0;
    }
    if (slot > WHALE_IES_CAPACITY) {
        return 0.0;
    }

    vec3 axis = normalize(travel_axis);
    vec3 to_light = normalize(light_position - world_position);
    vec3 tangent = ies_profile_tangent(axis);
    vec3 bitangent = normalize(cross(tangent, axis));

    float dot_product = clamp(dot(to_light, axis), -1.0, 1.0);
    float u = asin(dot_product) / WHALE_IES_PI + 0.5;
    float v = atan(-dot(to_light, tangent), -dot(to_light, bitangent)) /
                  (2.0 * WHALE_IES_PI) + 0.5;
    u = clamp(u, 0.0, 1.0);
    v = clamp(v, 0.0, 1.0);

    float index = slot - 1.0;
    float cell_x = mod(index, WHALE_IES_CELLS_X);
    float cell_y = floor(index / WHALE_IES_CELLS_X);
    vec2 pixel = vec2(WHALE_IES_INSET + 0.5 + u * WHALE_IES_SPAN,
                      WHALE_IES_INSET + 0.5 + v * WHALE_IES_SPAN);
    vec2 uv = (vec2(cell_x, cell_y) * WHALE_IES_CELL_SIZE + pixel) / WHALE_IES_ATLAS_SIZE;
    return textureLod(ies_atlas, uv, 0.0).r;
}

#endif
