#version 450

// Lantern Rift - fullscreen vertex stage for the post chain.
//
// One triangle covers the viewport, so the bright pass, both blur directions and the composite all share this
// stage and differ only in their fragment shader.

layout(location = 0) out vec2 v_uv;

void main() {
    vec2 corner = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    v_uv = corner;
    gl_Position = vec4(corner * 2.0 - 1.0, 1.0, 1.0);
}
