#version 450

// Fullscreen quad for the Strata software-raster debug resolve. A quad rather than the
// shared three-vertex fullscreen triangle: Vulkan's Y-down framebuffer makes the triangle's
// coverage depend on the viewport sign convention, while two explicit triangles cover the
// target in either case. UV (0, 0) is the top-left texel, matching the resolve image.

layout(location = 0) out vec2 v_uv;

const vec2 kPositions[6] = vec2[](
    vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(-1.0, 1.0),
    vec2(-1.0, 1.0), vec2(1.0, -1.0), vec2(1.0, 1.0));

const vec2 kUvs[6] = vec2[](
    vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(0.0, 1.0),
    vec2(0.0, 1.0), vec2(1.0, 0.0), vec2(1.0, 1.0));

void main() {
    gl_Position = vec4(kPositions[gl_VertexIndex], 0.0, 1.0);
    v_uv = kUvs[gl_VertexIndex];
}
