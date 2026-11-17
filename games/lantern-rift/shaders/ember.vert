#version 450

// Lantern Rift - embers.
//
// The particle buffer is static: each vertex carries where its ember was born, and the vertex shader moves it along
// its own life cycle from the frame time. Nothing is uploaded per frame, and the CPU never touches the particles.

layout(push_constant) uniform Push {
    mat4 view_proj;
    vec4 right;   // xyz camera right, w size
    vec4 up;      // xyz camera up,    w time
    vec4 camera;  // xyz eye,          w unused
} pc;

layout(location = 0) in vec3 in_anchor;
layout(location = 1) in vec2 in_corner;

layout(location = 0) out float v_fade;
layout(location = 1) out float v_heat;
layout(location = 2) out vec2 v_corner;

void main() {
    // Every ember has its own phase from its birth position, so a shared buffer does not pulse in lockstep.
    float seed = fract(sin(dot(in_anchor.xz, vec2(12.9898, 78.233))) * 43758.5453);
    float time = pc.up.w;
    float life = fract(time * (0.10 + 0.06 * seed) + seed);
    float rise = life * (4.5 + 3.5 * seed);
    float sway = sin(time * (0.6 + 0.5 * seed) + seed * 6.283) * (0.25 + 0.25 * seed);
    vec3 position = in_anchor + vec3(sway, rise, cos(time * (0.5 + 0.4 * seed) + seed * 3.1) * 0.22);

    // A billboard built from the camera basis: the ember faces the viewer without a per-particle orientation.
    vec3 corner = pc.right.xyz * in_corner.x + pc.up.xyz * in_corner.y;
    float size = pc.right.w * (0.55 + 0.45 * seed);
    vec3 world = position + corner * size;

    v_fade = sin(life * 3.14159);          // fade in and out over one life
    v_heat = 0.55 + 0.45 * seed;
    v_corner = in_corner;
    gl_Position = pc.view_proj * vec4(world, 1.0);
}
