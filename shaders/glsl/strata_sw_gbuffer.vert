#version 450

// Fullscreen quad for the visibility -> deferred GBuffer resolve. Two explicit triangles are
// used for the same reason as strata_sw_preview.vert: coverage must not depend on the sign of
// the viewport height. record_gbuffer() sets a positive-height viewport so gl_FragCoord.y is the
// visibility row directly.

const vec2 kPositions[6] = vec2[](
    vec2(-1.0, -1.0), vec2(1.0, -1.0), vec2(-1.0, 1.0),
    vec2(-1.0, 1.0), vec2(1.0, -1.0), vec2(1.0, 1.0));

void main() {
    gl_Position = vec4(kPositions[gl_VertexIndex], 0.0, 1.0);
}
