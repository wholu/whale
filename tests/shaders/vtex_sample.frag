#version 450
#extension GL_GOOGLE_include_directive : require

// Guarded GPU sampling test for the virtual texture. It drives the same
// vtex.glsl resolver the forward and deferred permutations use, with the
// texture set at binding 0 because this pipeline has a single set.

#define VTEX_SET 0
#include "vtex.glsl"

layout(location = 0) out vec4 out_color;

void main() {
    const vec2 uv = gl_FragCoord.xy / 64.0;
    const vec2 derivative = vec2(1.0 / 64.0);
    out_color = sample_virtual_texture(uv, derivative, derivative);
}
