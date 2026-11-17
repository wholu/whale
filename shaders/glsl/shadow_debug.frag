#version 450

// Debug: display the first shadow cascade's stored depth. 1.0 (cleared) is black, near geometry
// is bright.
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 2) uniform sampler2DArray shadow_map_raw;

void main() {
    // Fixed sample window: stretch the whole 2048 map over the 1280x720 window.
    vec2 uv = gl_FragCoord.xy / vec2(1280.0, 720.0);
    float depth = texture(shadow_map_raw, vec3(uv, 0.0)).r;
    out_color = vec4(vec3(1.0 - depth), 1.0);
}
