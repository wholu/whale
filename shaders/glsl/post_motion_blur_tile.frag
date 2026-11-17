#version 450

// Separable 16x16 tile reduction for motion blur. One pass handles the horizontal axis
// (output = ceil(width/16) x height) and one the vertical axis (output = tiles x tiles).
// Keeping the longest vector per tile is the reference PostProcessMotionBlur's FlattenCS behaviour.

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform TileParams {
    vec2 texel_size;
    uint horizontal;
    uint pad;
} params;

layout(set = 0, binding = 1) uniform sampler2D velocity_texture;

const int kTileSize = 16;

void main() {
    const ivec2 target = ivec2(gl_FragCoord.xy);
    const ivec2 size = textureSize(velocity_texture, 0);

    vec2 best = vec2(0.0);
    float best_length_squared = -1.0;
    for (int index = 0; index < kTileSize; ++index) {
        ivec2 sample_pixel;
        if (params.horizontal != 0u) {
            sample_pixel = ivec2(target.x * kTileSize + index, target.y);
        } else {
            sample_pixel = ivec2(target.x, target.y * kTileSize + index);
        }
        sample_pixel = clamp(sample_pixel, ivec2(0), size - ivec2(1));
        const vec2 velocity = texelFetch(velocity_texture, sample_pixel, 0).rg;
        const float length_squared = dot(velocity, velocity);
        if (length_squared > best_length_squared) {
            best = velocity;
            best_length_squared = length_squared;
        }
    }
    out_color = vec4(best, 0.0, 1.0);
}
