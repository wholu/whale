#version 450

// Composite for the ray-traced effects: blends shadow visibility and reflection hits on top of the
// deferred lit image.
//
// The shadow term multiplies the image by visibility; a fully lit pixel is unchanged (multiplied
// by 1), so the composite is idempotent when the shadow pass reported 1 everywhere. The reflection
// term adds `reflection * intensity * confidence` where confidence is zero for a miss and zero
// above the roughness cutoff, so a miss keeps the soft IBL specular already in the lit image.
//
// Whale-native choice: the composite is one full-screen fragment pass rather than a compute
// dispatch, so it can write the backbuffer directly and leaves the deferred pass unmodified.

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 frag_color;

layout(set = 0, binding = 0, std140) uniform RtCompositeParams {
    vec4 params0; // x = shadow strength, y = reflection strength, z = shadow active, w = reflection active
    vec4 params1; // x = debug view, y = unused, z = unused, w = unused
} p;

layout(set = 0, binding = 1) uniform sampler2D scene_tex;
layout(set = 0, binding = 2) uniform sampler2D shadow_tex;
layout(set = 0, binding = 3) uniform sampler2D reflection_tex;

void main() {
    vec3 scene = texture(scene_tex, v_uv).rgb;

    if (p.params0.z > 0.5) {
        float visibility = texture(shadow_tex, v_uv).r;
        scene *= mix(1.0, visibility, clamp(p.params0.x, 0.0, 1.0));
    }

    if (p.params0.w > 0.5) {
        vec4 reflection = texture(reflection_tex, v_uv);
        scene += reflection.rgb * reflection.a * p.params0.y;
    }

    frag_color = vec4(max(scene, vec3(0.0)), 1.0);
}
