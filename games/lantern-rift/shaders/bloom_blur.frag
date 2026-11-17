#version 450

// Lantern Rift - separable bloom blur.
//
// A gaussian approximated by five weights is separable, so a 9x9 blur costs two 9-tap passes instead of eighty-one
// taps. The direction arrives as a push constant, so horizontal and vertical share one shader and one pipeline.

layout(set = 0, binding = 0) uniform sampler2D source_image;

layout(push_constant) uniform Push {
    vec4 params;  // xy direction in texels, z unused, w unused
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

void main() {
    vec2 step_uv = pc.params.xy / vec2(textureSize(source_image, 0));

    // Weights follow the reference look: a wide, soft tail rather than a tight gaussian, because bloom that is
    // only a few pixels wide reads as a blur, not as light.
    const float weights[5] = float[](0.227027, 0.194594, 0.121621, 0.054054, 0.016216);

    vec3 sum = texture(source_image, v_uv).rgb * weights[0];
    for (int tap = 1; tap < 5; ++tap) {
        vec2 offset = step_uv * float(tap);
        sum += texture(source_image, v_uv + offset).rgb * weights[tap];
        sum += texture(source_image, v_uv - offset).rgb * weights[tap];
    }
    out_color = vec4(sum, 1.0);
}
