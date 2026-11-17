#version 450

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform BloomParams {
    vec2 texel_size; // texel size of the coarser (upsampled) level
    float threshold;
    float knee;
} params;

layout(set = 0, binding = 1) uniform sampler2D current_level;
layout(set = 0, binding = 2) uniform sampler2D coarser_level;

vec3 tent(vec2 uv, vec2 t) {
    vec3 result = texture(coarser_level, uv + t * vec2(-1.0, -1.0)).rgb * 1.0;
    result += texture(coarser_level, uv + t * vec2(0.0, -1.0)).rgb * 2.0;
    result += texture(coarser_level, uv + t * vec2(1.0, -1.0)).rgb * 1.0;
    result += texture(coarser_level, uv + t * vec2(-1.0, 0.0)).rgb * 2.0;
    result += texture(coarser_level, uv).rgb * 4.0;
    result += texture(coarser_level, uv + t * vec2(1.0, 0.0)).rgb * 2.0;
    result += texture(coarser_level, uv + t * vec2(-1.0, 1.0)).rgb * 1.0;
    result += texture(coarser_level, uv + t * vec2(0.0, 1.0)).rgb * 2.0;
    result += texture(coarser_level, uv + t * vec2(1.0, 1.0)).rgb * 1.0;
    return result / 16.0;
}

void main() {
    vec3 color = texture(current_level, v_uv).rgb + tent(v_uv, params.texel_size);
    if (any(isnan(color)) || any(isinf(color))) {
        color = vec3(0.0);
    }
    out_color = vec4(clamp(color, vec3(0.0), vec3(60000.0)), 1.0);
}
