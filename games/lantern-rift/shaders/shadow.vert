#version 450

// Shadow depth pass: position only, from the sun own camera.

layout(push_constant) uniform Push {
    mat4 view_proj;
} pc;

layout(location = 0) in vec3 in_position;

void main() {
    gl_Position = pc.view_proj * vec4(in_position, 1.0);
}
