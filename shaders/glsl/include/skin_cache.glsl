#ifndef WHALE_SKIN_CACHE_GLSL
#define WHALE_SKIN_CACHE_GLSL

// Vertex-side reader for the GPU skin cache (compute pass gpu_skin_cache.comp).
//
// The compute pass already evaluated the bind-pose palette once for the whole
// vertex stream and wrote animated positions, normals and tangents into three
// storage arrays indexed by the input vertex index. The raster path therefore
// only fetches the cache record for this vertex; it does not carry joint
// indices/weights and it does not evaluate a palette per draw.
//
// The cache arrays have one vec4 entry per input vertex, so gl_VertexIndex is
// the cache index for an indexed draw whose index buffer is the bind-pose mesh
// index buffer. WHALE_SKIN_CACHE_SET is the descriptor set index reserved for the
// cache in the consuming pipeline layout: 4 in the forward PBR layout (after
// camera/material/IBL/shadow) and 2 in the depth-only shadow layout (after the
// per-cascade block and the material block).

#ifndef WHALE_SKIN_CACHE_SET
#define WHALE_SKIN_CACHE_SET 4
#endif

// Bindings match the compute descriptor set in GpuSkinCache.h: the vertex stage
// only reads bindings 2 (positions), 3 (normals) and 4 (tangents); bindings 0
// (bind-pose stream) and 1 (palette) stay compute-only.
layout(set = WHALE_SKIN_CACHE_SET, binding = 2, std430) readonly buffer SkinCachePositions {
    vec4 skin_cache_positions[];
};
layout(set = WHALE_SKIN_CACHE_SET, binding = 3, std430) readonly buffer SkinCacheNormals {
    vec4 skin_cache_normals[];
};
layout(set = WHALE_SKIN_CACHE_SET, binding = 4, std430) readonly buffer SkinCacheTangents {
    vec4 skin_cache_tangents[];
};

// Positions carry w = 1. Normals carry w = 0. Tangents carry the handedness
// sign in w: source glTF handedness multiplied by sign(det(palette rotation)).
vec4 whale_skin_cache_position() {
    return skin_cache_positions[gl_VertexIndex];
}

vec4 whale_skin_cache_normal() {
    return skin_cache_normals[gl_VertexIndex];
}

vec4 whale_skin_cache_tangent() {
    return skin_cache_tangents[gl_VertexIndex];
}

#endif // WHALE_SKIN_CACHE_GLSL
