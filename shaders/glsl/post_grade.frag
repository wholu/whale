#version 450

// Grading LUT pass. The 32^3 volume lives in a 1024x32 RGBA8 strip; the shader log-encodes the
// scene-linear colour (the reference LinToLog: 14 stops, grey 0.18, index grey 444/1023), samples the two
// neighbouring slices with hardware bilinear filtering, lerps on blue, then log-decodes.
// Mirrors PostReference.cpp sample_grading_lut().

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform GradeParams {
    float lut_size;
    float black_offset;
    float enabled;
    float pad;
} params;

layout(set = 0, binding = 1) uniform sampler2D source_texture;
layout(set = 0, binding = 2) uniform sampler2D lut_texture;

const float kLinearRange = 14.0;
const float kLinearGrey = 0.18;
const float kExposureGrey = 444.0;

float lin_to_log(float linear) {
    const float value = max(linear, 1.0e-6);
    const float encoded = log2(value) / kLinearRange - log2(kLinearGrey) / kLinearRange +
                          kExposureGrey / 1023.0;
    return clamp(encoded, 0.0, 1.0);
}

float log_to_lin(float encoded) {
    return exp2((encoded - kExposureGrey / 1023.0) * kLinearRange) * kLinearGrey;
}

void main() {
    const vec3 linear = max(texture(source_texture, v_uv).rgb, vec3(0.0));
    if (params.enabled < 0.5) {
        out_color = vec4(linear, 1.0);
        return;
    }

    const float size = max(params.lut_size, 2.0);
    const float scale = size - 1.0;
    const vec3 coord = clamp(vec3(lin_to_log(linear.x + params.black_offset),
                                  lin_to_log(linear.y + params.black_offset),
                                  lin_to_log(linear.z + params.black_offset)),
                             0.0, 1.0) *
                       scale;

    const float slice0 = floor(coord.z);
    const float fraction = coord.z - slice0;
    const float width = size * size;
    const float u0 = (slice0 * size + coord.x + 0.5) / width;
    const float u1 = (min(slice0 + 1.0, size - 1.0) * size + coord.x + 0.5) / width;
    const float v = (coord.y + 0.5) / size;

    const vec3 slice_a = texture(lut_texture, vec2(u0, v)).rgb;
    const vec3 slice_b = texture(lut_texture, vec2(u1, v)).rgb;
    const vec3 graded = mix(slice_a, slice_b, fraction);

    const vec3 decoded = vec3(log_to_lin(graded.x) - params.black_offset,
                              log_to_lin(graded.y) - params.black_offset,
                              log_to_lin(graded.z) - params.black_offset);
    out_color = vec4(max(decoded, vec3(0.0)), 1.0);
}
