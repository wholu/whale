#version 450

// Full-resolution depth-of-field composite: bilinearly upsample the gathered half-res colour
// and blend towards it when the CoC is large enough to be visible. Below one pixel of CoC the
// sharp source is kept, which is what makes the on/off golden differ only where blur exists.

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0, std140) uniform CompositeParams {
    vec4 info; // full width, full height, max CoC pixels at full resolution, unused
} params;

layout(set = 0, binding = 1) uniform sampler2D source_texture;
layout(set = 0, binding = 2) uniform sampler2D gathered_texture;
layout(set = 0, binding = 3) uniform sampler2D color_coc_texture;

void main() {
    const vec3 sharp = texture(source_texture, v_uv).rgb;
    const vec3 blurred = texture(gathered_texture, v_uv).rgb;
    const float coc_pixels = abs(texture(color_coc_texture, v_uv).a) * params.info.z;
    const float mix_amount = smoothstep(0.5, 1.5, coc_pixels);
    out_color = vec4(mix(sharp, blurred, mix_amount), 1.0);
}
