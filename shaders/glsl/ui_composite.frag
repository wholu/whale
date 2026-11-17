#version 450

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

// x = 1 when the swapchain is an sRGB format. The UI target is UNORM and holds
// display-referred sRGB values; writing those into an sRGB attachment would encode
// them twice. Decode to linear here so the hardware re-encodes exactly once.
layout(set = 0, binding = 0, std140) uniform CompositeParams {
    vec4 params;
} composite;

layout(set = 0, binding = 1) uniform sampler2D ui_texture;

vec3 srgb_to_linear(vec3 color) {
    vec3 low = color / 12.92;
    vec3 high = pow((color + 0.055) / 1.055, vec3(2.4));
    return mix(high, low, lessThanEqual(color, vec3(0.04045)));
}

void main() {
    vec2 uv = v_uv;
    if (composite.params.y > 0.5) {
        uv.y = 1.0 - uv.y;
    }
    vec4 ui = texture(ui_texture, uv);
    vec3 color = composite.params.x > 0.5 ? srgb_to_linear(ui.rgb) : ui.rgb;
    out_color = vec4(color, ui.a);
}
