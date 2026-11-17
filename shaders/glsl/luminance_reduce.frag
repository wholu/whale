#version 450

layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform LuminanceParams {
    ivec2 source_size;
    ivec2 target_size;
} params;

layout(set = 0, binding = 1) uniform sampler2D source_luminance;

// Log-luminance reduction. The 4x4 footprint is stretched to the actual source/target ratio so
// the odd final steps (e.g. 5x3 -> 2x2 -> 1x1) still cover the whole image.
void main() {
    const vec2 scale = vec2(params.source_size) / max(vec2(params.target_size), vec2(1.0));
    const ivec2 base = ivec2(vec2(ivec2(gl_FragCoord.xy)) * scale);
    const ivec2 step = ivec2(max(vec2(1.0), floor(scale)));

    float sum = 0.0;
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const ivec2 p = min(base + ivec2(x, y) * step, params.source_size - ivec2(1, 1));
            sum += texelFetch(source_luminance, p, 0).r;
        }
    }
    out_color = vec4(sum / 16.0, 0.0, 0.0, 1.0);
}
