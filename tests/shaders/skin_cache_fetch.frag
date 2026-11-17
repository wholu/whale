#version 450

// Test-only fragment module. The fetch results are written from the vertex
// stage (storage buffer writes need no extra device feature there); this shader
// only satisfies the color attachment.
layout(location = 0) out vec4 out_color;

void main() {
    out_color = vec4(1.0);
}
