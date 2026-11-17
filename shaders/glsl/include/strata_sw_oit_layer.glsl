// strata_sw_oit_layer.glsl - shared layer-colour rule for the opt-in StrataSwPass
// OIT accumulation modules (weighted-blended and exact-ordering).
//
// The rule is the one shaders/glsl/strata_sw_raster.comp and the CPU oracle apply:
// the albedo fetch at the transformed UV multiplies the material's base colour, and
// a masked layer takes its alpha from the alpha texture and is discarded below the
// cutoff. Untextured, the layer colour is the material's constant base colour and
// every fragment survives. A NaN alpha keeps the fragment, because a NaN comparison
// is false.
//
// Both accumulation modules include this file and compile with the same
// STRATA_SW_OIT_TEXTURED define, so the two permutations shade a fragment the same
// way. The sampled-image array is declared here rather than in each module: it is
// OIT binding 4, and the untextured permutation does not declare it at all.

#ifndef WHALE_STRATA_SW_OIT_LAYER_GLSL
#define WHALE_STRATA_SW_OIT_LAYER_GLSL

#if defined(STRATA_SW_OIT_TEXTURED) && STRATA_SW_OIT_TEXTURED
// The same combined-image-sampler array the visibility raster binds: slot 0 is the
// 1x1 fallback, slots 1..N are the uploaded material textures. A compute stage has
// no derivatives, so the shader pins mip 0 - the level the CPU oracle samples and
// the resolve selects at magnification.
layout(set = 0, binding = 4) uniform sampler2D material_textures[];

bool oit_layer_color(vec4 base_color, vec2 uv, vec4 uv_transform, uvec4 texture_indices,
                     uint material_flags, float material_base_alpha, float alpha_cutoff,
                     uint bound_texture_slots, out vec4 shaded) {
    shaded = base_color;
    const vec2 transformed = uv * uv_transform.zw + uv_transform.xy;
    const uint albedo_slot = texture_indices.x;
    if (albedo_slot != 0xFFFFFFFFu && albedo_slot < bound_texture_slots) {
        shaded = clamp(shaded * textureLod(material_textures[nonuniformEXT(albedo_slot)],
                                           transformed, 0.0),
                       vec4(0.0), vec4(1.0));
    }
    if ((material_flags & 1u) == 0u) {
        return true; // not masked: every fragment survives
    }
    float alpha = shaded.a;
    const uint alpha_slot = texture_indices.w;
    if (alpha_slot != 0xFFFFFFFFu && alpha_slot < bound_texture_slots) {
        alpha = textureLod(material_textures[nonuniformEXT(alpha_slot)], transformed, 0.0).a *
                material_base_alpha;
    }
    return !(alpha < alpha_cutoff);
}
#endif

#endif // WHALE_STRATA_SW_OIT_LAYER_GLSL