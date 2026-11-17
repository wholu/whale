#version 450

// Energy-preserving 3x3 unsharp at output resolution.
// centre = 1 + 8s/9, every other tap = -s/9: the kernel sums to 1, so a flat field is
// unchanged. Mirrors renderer::rivet::sharpen_kernel().

layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform RivetSharpenParams {
    vec4 control; // width, height, sharpness, unused
} params;

layout(set = 0, binding = 1) uniform sampler2D source_texture;

void main() {
    const ivec2 size = ivec2(params.control.xy);
    const ivec2 max_pixel = size - ivec2(1);
    const ivec2 pixel = clamp(ivec2(gl_FragCoord.xy), ivec2(0), max_pixel);
    const float strength = clamp(params.control.z, 0.0, 1.0);

    vec3 result = vec3(0.0);
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const bool center = x == 0 && y == 0;
            const float weight = center ? 1.0 + strength * 8.0 / 9.0 : -strength / 9.0;
            result += texelFetch(source_texture, clamp(pixel + ivec2(x, y), ivec2(0), max_pixel), 0).rgb *
                      weight;
        }
    }

    if (any(isnan(result)) || any(isinf(result))) {
        result = texelFetch(source_texture, pixel, 0).rgb;
    }
    out_color = vec4(max(result, vec3(0.0)), 1.0);
}
