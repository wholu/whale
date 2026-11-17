#version 450

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform BloomParams {
    vec2 texel_size;
    float threshold;
    float knee;
} params;

layout(set = 0, binding = 1) uniform sampler2D source_color;
layout(set = 0, binding = 2) uniform sampler2D exposure_texture;

void main() {
    vec3 hdr = max(texture(source_color, v_uv).rgb, vec3(0.0));
    float exposure = exp2(texelFetch(exposure_texture, ivec2(0), 0).r);
    vec3 scaled = max(hdr * exposure, vec3(0.0));

    float lum = dot(scaled, vec3(0.2126, 0.7152, 0.0722));
    float soft = clamp((lum - params.threshold + params.knee) / (2.0 * params.knee + 1.0e-5), 0.0, 1.0);
    float weight = max(lum - params.threshold, 0.0) + soft * soft * params.knee;
    vec3 color = scaled * (weight / max(lum, 1.0e-5));

    if (any(isnan(color)) || any(isinf(color))) {
        color = vec3(0.0);
    }
    out_color = vec4(clamp(color, vec3(0.0), vec3(60000.0)), 1.0);
}
