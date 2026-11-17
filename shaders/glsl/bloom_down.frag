#version 450

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform BloomParams {
    vec2 texel_size;
    float threshold;
    float knee;
} params;

layout(set = 0, binding = 1) uniform sampler2D source_color;
layout(set = 0, binding = 2) uniform sampler2D unused_prev;

// 13-tap downsample (Karis / Call of Duty). Weights sum to 0.875, so normalize; this keeps the
// energy stable across levels, which the bloom energy gate depends on.
void main() {
    vec2 uv = v_uv;
    vec2 t = params.texel_size;
    vec3 a = texture(source_color, uv + t * vec2(-2.0, 2.0)).rgb;
    vec3 b = texture(source_color, uv + t * vec2(0.0, 2.0)).rgb;
    vec3 c = texture(source_color, uv + t * vec2(2.0, 2.0)).rgb;
    vec3 d = texture(source_color, uv + t * vec2(-1.0, 1.0)).rgb;
    vec3 e = texture(source_color, uv + t * vec2(1.0, 1.0)).rgb;
    vec3 f = texture(source_color, uv + t * vec2(-2.0, 0.0)).rgb;
    vec3 g = texture(source_color, uv).rgb;
    vec3 h = texture(source_color, uv + t * vec2(2.0, 0.0)).rgb;
    vec3 i = texture(source_color, uv + t * vec2(-1.0, -1.0)).rgb;
    vec3 j = texture(source_color, uv + t * vec2(1.0, -1.0)).rgb;
    vec3 k = texture(source_color, uv + t * vec2(-2.0, -2.0)).rgb;
    vec3 l = texture(source_color, uv + t * vec2(0.0, -2.0)).rgb;
    vec3 m = texture(source_color, uv + t * vec2(2.0, -2.0)).rgb;

    vec3 color = g * 0.125 + (d + e + i + j) * 0.125 + (a + b + c + f + h + k + l + m) * 0.03125;
    color /= 0.875;
    if (any(isnan(color)) || any(isinf(color))) {
        color = vec3(0.0);
    }
    out_color = vec4(clamp(color, vec3(0.0), vec3(60000.0)), 1.0);
}
