#version 450
#extension GL_GOOGLE_include_directive : require

// Landscape sample final composite: radial chromatic aberration + a soft vignette over the
// rendered scene. The scene renders into an offscreen color target; this pass samples it three
// times with a per-channel radial offset (red outward, blue inward — the classic lens fringe)
// and darkens the frame corners. Push carries the strengths so the demo keeps a single
// pipeline for any tuning.

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

layout(set = 0, binding = 0) uniform sampler2D scene_texture;

layout(push_constant) uniform PostPush {
    vec4 aberration; // x = fringe strength (uv units at the frame edge), yzw unused
    vec4 vignette;   // x intensity, y softness, zw unused
} push;

void main() {
    const vec2 centred = v_uv - 0.5;
    const float radius2 = dot(centred, centred);

    // Chromatic aberration: offset grows with the squared radius, so the frame centre stays
    // clean and the fringe concentrates at the edges like a real lens.
    const vec2 offset = centred * (radius2 * push.aberration.x);
    const float r = texture(scene_texture, v_uv + offset).r;
    const vec2 gb = texture(scene_texture, v_uv).gb;
    const float b = texture(scene_texture, v_uv - offset).b;
    vec3 color = vec3(r, gb.x, b);

    // Vignette: darkening grows with the squared radius, scaled by the intensity.
    const float vignette_mask = 1.0 - clamp(radius2 * 2.6, 0.0, 1.0) * push.vignette.x;
    color *= vignette_mask;

    out_color = vec4(color, 1.0);
}
