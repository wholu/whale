#version 450

// Lantern Rift - ember shading.
//
// Additive and radial: an ember is light, not a surface. The falloff is squared so the centre survives the tone
// curve while the edge disappears, which is what makes a particle read as a spark rather than a dot.

layout(location = 0) in float v_fade;
layout(location = 1) in float v_heat;
layout(location = 2) in vec2 v_corner;
layout(location = 0) out vec4 out_color;

void main() {
    out_color = vec4(0.0, 0.0, 0.0, 1.0);

    // Rebuild a disc from the interpolated corner: the quad is only a carrier, the shape comes from the distance to
    // the fragment, clamped so no fragment escapes the quad.
    vec2 local = v_corner;
    float radius = dot(local, local);
    float mask = clamp(1.0 - radius, 0.0, 1.0);
    vec3 warm = mix(vec3(1.0, 0.35, 0.08), vec3(1.0, 0.82, 0.45), v_heat);
    out_color = vec4(warm * mask * mask * v_fade * 3.2, 1.0);
}
