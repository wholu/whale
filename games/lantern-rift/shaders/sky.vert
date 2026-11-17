#version 450

// Lantern Rift - the sky quad.
//
// A single triangle large enough to cover the screen. The sky is drawn first with depth test and write off, so
// it fills only what the rift does not: no sky box, no cube map, no texture, just maths that matches every
// reference frame in this project (zero assets).

layout(location = 0) out vec2 v_ndc;

void main() {
    // Fullscreen triangle: (0,0), (2,0), (0,2) in NDC covers the viewport with three vertices.
    vec2 corner = vec2(float((gl_VertexIndex << 1) & 2), float(gl_VertexIndex & 2));
    v_ndc = corner * 2.0 - 1.0;
    gl_Position = vec4(v_ndc, 1.0, 1.0);
}
