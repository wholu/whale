#version 450

// Lantern Rift - bloom bright pass.
//
// Everything above a threshold is kept and downsampled 2x2 in the same tap. A hard threshold makes bloom flicker
// when a pixel crosses it, so the knee softens: below `threshold` nothing, above `threshold + knee` full weight.

layout(set = 0, binding = 0) uniform sampler2D source_image;

layout(push_constant) uniform Push {
    vec4 params;  // x threshold, y knee, z unused, w unused
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

void main() {
    // Four taps at the corners of the destination pixel: the destination is half resolution, so this both
    // averages the source and halves it in one sample group.
    vec2 texel = 1.0 / vec2(textureSize(source_image, 0));
    vec2 offset = texel * 0.5;
    vec3 sum = texture(source_image, v_uv + vec2(-offset.x, -offset.y)).rgb;
    sum += texture(source_image, v_uv + vec2(offset.x, -offset.y)).rgb;
    sum += texture(source_image, v_uv + vec2(-offset.x, offset.y)).rgb;
    sum += texture(source_image, v_uv + vec2(offset.x, offset.y)).rgb;
    sum *= 0.25;

    float luma = dot(sum, vec3(0.2126, 0.7152, 0.0722));
    float threshold = pc.params.x;
    float knee = max(pc.params.y, 0.0001);
    float weight = clamp((luma - threshold) / knee, 0.0, 1.0);
    out_color = vec4(sum * weight, 1.0);
}
