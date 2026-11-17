#version 450

// Additive core for the instanced Lux demo orbs. The colour is already linear and scaled by
// the light intensity; the rim term keeps the centre readable without clipping the whole sphere.

layout(location = 0) in vec3 v_color;
layout(location = 1) in float v_rim;

layout(location = 0) out vec4 out_color;

void main() {
    out_color = vec4(v_color * v_rim * 0.35, 1.0);
}
