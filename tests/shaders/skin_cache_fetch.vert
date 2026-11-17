#version 450

#extension GL_GOOGLE_include_directive : require

// Test-only vertex module: reads the GPU skin cache through the shipping
// include and stores every fetched record into a host-visible storage buffer at
// gl_VertexIndex. Set 0 is the GpuSkinCache descriptor layout and is supplied by
// the pipeline layout, so this module proves the vertex stage can bind that set.
#include "skin_cache.glsl"

layout(set = 1, binding = 0, std430) writeonly buffer FetchResult {
    vec4 fetched[];
};

layout(push_constant) uniform Push {
    uint triangle_count;
} pc;

void main() {
    // gl_VertexIndex is the cache index, exactly like the shipping PBR and
    // shadow modules. Three consecutive vertices form one column-wide triangle.
    const uint base = gl_VertexIndex * 3u;
    fetched[base + 0u] = whale_skin_cache_position();
    fetched[base + 1u] = whale_skin_cache_normal();
    fetched[base + 2u] = whale_skin_cache_tangent();

    const uint triangle = gl_VertexIndex / 3u;
    const uint corner = gl_VertexIndex % 3u;
    const float x0 = float(triangle) / float(pc.triangle_count) * 2.0 - 1.0;
    const float x1 = float(triangle + 1u) / float(pc.triangle_count) * 2.0 - 1.0;
    const float xm = 0.5 * (x0 + x1);
    vec2 position = corner == 0u ? vec2(x0, -1.0)
                  : corner == 1u ? vec2(x1, -1.0)
                                 : vec2(xm, 1.0);
    gl_Position = vec4(position, 0.0, 1.0);
}
