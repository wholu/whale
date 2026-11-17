#ifndef WHALE_MATERIAL_GLSL
#define WHALE_MATERIAL_GLSL

#define MATERIAL_FLAG_ALPHA_MASK  (1u << 0)
#define MATERIAL_FLAG_DOUBLE_SIDED (1u << 1)
#define MATERIAL_FLAG_NORMAL_MAP  (1u << 2)
#define MATERIAL_FLAG_EMISSIVE    (1u << 3)
#define MATERIAL_FLAG_OCCLUSION   (1u << 4)
#define MATERIAL_FLAG_NO_SHADOW   (1u << 5)
#define MATERIAL_FLAG_TOON        (1u << 6)
#define MATERIAL_FLAG_HAIR        (1u << 7)
#define MATERIAL_FLAG_SKIN        (1u << 8)
#define MATERIAL_FLAG_LAYERED_COVERAGE_MASK (1u << 9)
#define MATERIAL_FLAG_EYE         (1u << 10)
#define MATERIAL_FLAG_UNLIT       (1u << 11)
#define MATERIAL_FLAG_TOON_PBR_SPECULAR (1u << 12)
#define MATERIAL_FLAG_CLEARCOAT   (1u << 13)
#define MATERIAL_FLAG_SHEEN       (1u << 14)
#define MATERIAL_FLAG_ANISOTROPY  (1u << 15)
#define MATERIAL_FLAG_TRANSMISSION (1u << 16)
// Face-lane sub-flags. Tooth selects enamel/dentine shading; Lip selects the
// warmer, glossier mouth surface. Both only branch inside the face shader.
#define MATERIAL_FLAG_TOOTH       (1u << 17)
#define MATERIAL_FLAG_LIP         (1u << 18)
#define MATERIAL_FLAG_LOBE_MASK   (MATERIAL_FLAG_CLEARCOAT | MATERIAL_FLAG_SHEEN | \
                                   MATERIAL_FLAG_ANISOTROPY | MATERIAL_FLAG_TRANSMISSION)

vec2 transform_uv(vec2 uv, vec4 uv_transform) {
    return uv * uv_transform.zw + uv_transform.xy;
}

#endif
