#version 450

// Object mask for the screen-space stencil outline. Toon/NPR materials draw with this trivial
// fragment stage into a single-channel target while the opaque depth buffer rejects hidden
// fragments. The fullscreen outline pass then dilates this coverage by the authored width.
layout(location = 0) in vec3 v_world_position;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec4 v_tangent;
layout(location = 4) in float v_view_depth;
layout(location = 5) in vec2 v_velocity;

layout(location = 0) out vec4 out_mask;

void main() {
    out_mask = vec4(1.0);
}
