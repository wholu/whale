#ifndef WHALE_LIGHT_FUNCTION_GLSL
#define WHALE_LIGHT_FUNCTION_GLSL

// Light-function projection for the Lux lighting pass.
//
// A function is an authored grayscale pattern in a 512x512 RGBA8 atlas: 4x4 cells of 128x128
// texels, two-texel replicated border, profile texels 2..125. The atlas stores sqrt(value); the
// shader filters the encoded values and squares the sample, the same encode/decode pair as the
// reference's gamma-compressed light-function texture.
//
// Records are 80 bytes and indexed by the canonical Lux light-buffer position (the same index the
// R2 index buffer stores, so the sample must build the records in canonical_light_order()). A
// record carries:
//   params.x = fade distance
//   params.y = disabled brightness
//   params.z = 1-based atlas slot (0 disables the function)
//   params.w = tan(outer cone) for spot lights, -1 for point lights
//   world_to_light = column-major world -> light transform, travel axis local +Z
//
// The CPU twin is light_function::make_record() / project_uv() / fade_alpha() / evaluate().

struct LightFunctionRecord {
    vec4 params;
    mat4 world_to_light;
};

layout(set = 0, binding = 6, std430) readonly buffer LightFunctionRecordBuffer {
    LightFunctionRecord records[];
} light_function_records;

layout(set = 0, binding = 7) uniform sampler2D light_function_atlas;

const float WHALE_LIGHT_FUNCTION_CELLS_X = 4.0;
const float WHALE_LIGHT_FUNCTION_CELL_SIZE = 128.0;
const float WHALE_LIGHT_FUNCTION_ATLAS_SIZE = 512.0;
const float WHALE_LIGHT_FUNCTION_INSET = 2.0;
const float WHALE_LIGHT_FUNCTION_SPAN = 123.0; // centre-to-centre distance of the 124 profile texels
const float WHALE_LIGHT_FUNCTION_CAPACITY = 16.0;

// Reference fade: saturate((fade_distance - view_distance) / (fade_distance * 0.2)). A
// non-positive fade distance disables fading.
float light_function_fade(vec3 world_position, vec3 camera_position, float fade_distance) {
    if (fade_distance <= 0.0) {
        return 1.0;
    }
    float view_distance = distance(world_position, camera_position);
    return saturate((fade_distance - view_distance) / (fade_distance * 0.2));
}

// Projects the receiver with record `index`. Returns 1 when the slot is 0, 0 for a slot above the
// atlas capacity or a degenerate projection, and otherwise the sampled value blended from
// disabled brightness by the distance fade.
float light_function_multiplier(vec3 world_position, vec3 camera_position, uint index) {
    if (index >= uint(light_function_records.records.length())) {
        return 1.0;
    }
    vec4 record_params = light_function_records.records[index].params;
    float slot = record_params.z;
    if (slot < 0.5) {
        return 1.0;
    }
    if (slot > WHALE_LIGHT_FUNCTION_CAPACITY) {
        return 0.0;
    }

    vec4 homogeneous = light_function_records.records[index].world_to_light * vec4(world_position, 1.0);
    if (abs(homogeneous.w) < 1.0e-6) {
        return 0.0;
    }
    vec3 local = homogeneous.xyz / homogeneous.w;

    vec2 uv;
    if (record_params.w >= 0.0) {
        float denominator = local.z * record_params.w;
        if (abs(denominator) < 1.0e-6) {
            return 0.0;
        }
        uv = local.xy / denominator * 0.5 + 0.5;
    } else {
        vec3 unit = normalize(local);
        if (dot(unit, unit) < 0.5) {
            return 0.0;
        }
        const float pi = 3.14159265358979323846;
        uv = vec2((atan(unit.y, unit.x) + pi) / (2.0 * pi),
                  acos(clamp(unit.z, -1.0, 1.0)) / pi);
    }

    uv = fract(uv);

    float cell_index = slot - 1.0;
    float cell_x = mod(cell_index, WHALE_LIGHT_FUNCTION_CELLS_X);
    float cell_y = floor(cell_index / WHALE_LIGHT_FUNCTION_CELLS_X);
    vec2 pixel = vec2(WHALE_LIGHT_FUNCTION_INSET + 0.5 + uv.x * WHALE_LIGHT_FUNCTION_SPAN,
                      WHALE_LIGHT_FUNCTION_INSET + 0.5 + uv.y * WHALE_LIGHT_FUNCTION_SPAN);
    vec2 atlas_uv =
        (vec2(cell_x, cell_y) * WHALE_LIGHT_FUNCTION_CELL_SIZE + pixel) / WHALE_LIGHT_FUNCTION_ATLAS_SIZE;

    float encoded = textureLod(light_function_atlas, atlas_uv, 0.0).r;
    float sampled = encoded * encoded;
    float alpha = light_function_fade(world_position, camera_position, record_params.x);
    return record_params.y + (sampled - record_params.y) * alpha;
}

#endif
