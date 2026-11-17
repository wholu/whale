#version 450

// Eight-tap gather along the tile's longest velocity vector. The tile size (16) matches the reference
// kMotionBlurFilterTileSize; taps are symmetric around the pixel so the shutter is centred.

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform BlurParams {
    vec2 resolution;
    float max_pixels;
    float shutter;
    uint taps;
    uint pad0;
    uint pad1;
    uint pad2;
} params;

layout(set = 0, binding = 1) uniform sampler2D source_texture;
layout(set = 0, binding = 2) uniform sampler2D tile_texture;

const int kTileSize = 16;

void main() {
    const ivec2 pixel = ivec2(gl_FragCoord.xy);
    const ivec2 tile_count = textureSize(tile_texture, 0);
    const ivec2 tile = clamp(pixel / kTileSize, ivec2(0), tile_count - ivec2(1));
    const vec2 velocity_uv = texelFetch(tile_texture, tile, 0).rg;

    vec2 velocity_px = velocity_uv * params.resolution * params.shutter;
    const float length_px = length(velocity_px);
    if (length_px > params.max_pixels && length_px > 1.0e-5) {
        velocity_px *= params.max_pixels / length_px;
    }

    if (length(velocity_px) < 0.5) {
        out_color = vec4(texture(source_texture, v_uv).rgb, 1.0);
        return;
    }

    const int taps = int(max(params.taps, 2u));
    vec3 accum = vec3(0.0);
    for (int index = 0; index < taps; ++index) {
        const float t = (float(index) + 0.5) / float(taps) - 0.5;
        const vec2 offset = velocity_px * t / params.resolution;
        accum += texture(source_texture, v_uv + offset).rgb;
    }
    out_color = vec4(accum / float(taps), 1.0);
}
