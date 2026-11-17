#version 450

layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform LuminanceParams {
    ivec2 source_size;
    ivec2 target_size;
} params;

layout(set = 0, binding = 1) uniform sampler2D source_color;

// Full-resolution HDR -> quarter-resolution log luminance. Each output texel is a 4x4 box,
// which is enough for adaptation and stays cheap without compute.
void main() {
    const ivec2 base = ivec2(gl_FragCoord.xy) * 4;
    vec3 sum = vec3(0.0);
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const ivec2 p = min(base + ivec2(x, y), params.source_size - ivec2(1, 1));
            sum += max(texelFetch(source_color, p, 0).rgb, vec3(0.0));
        }
    }
    const float luma = dot(sum / 16.0, vec3(0.2126, 0.7152, 0.0722));
    out_color = vec4(log2(max(luma, 1.0e-4)), 0.0, 0.0, 1.0);
}
