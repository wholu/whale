#ifndef WHALE_SKINNING_GLSL
#define WHALE_SKINNING_GLSL

// 128 model-space skinning matrices, set 1 binding 5 (see Material.h). Four
// influences are normalized at import, so the blend is affine. Indices are
// floats on the CPU because the RHI exposes only Float32 vertex formats.
layout(set = 1, binding = 5, std140) uniform SkinPalette {
    mat4 bones[128];
} skin_palette;

#ifdef WHALE_PREV_PALETTE
// v2: previous-frame palette at set 1 binding 7. The default page shader has no
// such block, so existing pipelines are byte-identical; this permutation uses it
// to reproduce the CPU `prev_skin_palette` path for velocity.
layout(set = 1, binding = 7, std140) uniform PrevSkinPalette {
    mat4 bones[128];
} prev_skin_palette;

mat4 whale_prev_skin_matrix(vec4 joints, vec4 weights) {
    ivec4 indices = clamp(ivec4(joints + 0.5), ivec4(0), ivec4(127));
    return weights.x * prev_skin_palette.bones[indices.x] +
           weights.y * prev_skin_palette.bones[indices.y] +
           weights.z * prev_skin_palette.bones[indices.z] +
           weights.w * prev_skin_palette.bones[indices.w];
}
#endif

mat4 whale_skin_matrix(vec4 joints, vec4 weights) {
    ivec4 indices = clamp(ivec4(joints + 0.5), ivec4(0), ivec4(127));
    return weights.x * skin_palette.bones[indices.x] +
           weights.y * skin_palette.bones[indices.y] +
           weights.z * skin_palette.bones[indices.z] +
           weights.w * skin_palette.bones[indices.w];
}

#endif // WHALE_SKINNING_GLSL
