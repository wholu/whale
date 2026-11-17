#version 450

// Lantern Rift - the rift itself.
//
// The camera arrives as push constants: the rift is static and the camera moves, so nothing here needs a
// uniform buffer or a descriptor set. Four lanterns travel with the camera block because four is what fits in
// the 128-byte push constant guarantee; the game hands over the four nearest.

layout(push_constant) uniform Push {
    mat4 view_proj;
    vec4 lantern[4];   // xyz position, w radius
    vec4 camera;       // xyz eye, w lantern count
    vec4 tint;         // rgb sun colour, w ambient
} pc;

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec3 in_color;
layout(location = 3) in vec2 in_kind;
layout(location = 4) in vec4 in_shadow;  // baked light-space shadow coordinate

layout(location = 0) out vec3 v_normal;
layout(location = 1) out vec3 v_color;
layout(location = 2) out vec3 v_world;
layout(location = 3) out float v_kind;
layout(location = 4) out vec4 v_shadow;

void main() {
    v_normal = in_normal;
    v_color = in_color;
    v_world = in_position;
    v_kind = in_kind.x;
    v_shadow = in_shadow;
    gl_Position = pc.view_proj * vec4(in_position, 1.0);
}
