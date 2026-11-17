#include "whale/renderer/Material.h"
#include "test_framework.h"

#include <cstddef>

using namespace whale;

// The toon block extends the M5 material UBO. These offsets are the shader contract in
// shaders/glsl/pbr.frag and outline.vert/frag, so a mismatch must fail before a pipeline is
// created.
TEST_CASE(toon_material_layout) {
    CHECK(sizeof(renderer::MaterialUniforms) == 464);
    CHECK(offsetof(renderer::MaterialUniforms, uv_transform) == 256);
    CHECK(offsetof(renderer::MaterialUniforms, layered_index) == 248);
    // The forward clearcoat IOR occupies the former pad slot; the lightmap lane appends the
    // trailing 32 bytes, so every pre-lightmap offset stays fixed.
    CHECK(offsetof(renderer::MaterialUniforms, clearcoat_ior) == 252);
    CHECK(offsetof(renderer::MaterialUniforms, toon_params) == 272);
    CHECK(offsetof(renderer::MaterialUniforms, toon_shadow_tint) == 288);
    CHECK(offsetof(renderer::MaterialUniforms, toon_outline_color) == 304);
    CHECK(offsetof(renderer::MaterialUniforms, toon_skin_tint) == 320);
    CHECK(offsetof(renderer::MaterialUniforms, eye_params) == 336);
    CHECK(offsetof(renderer::MaterialUniforms, hair_params) == 352);
    CHECK(offsetof(renderer::MaterialUniforms, lobe_params) == 368);
    CHECK(offsetof(renderer::MaterialUniforms, lobe_params2) == 384);
    // Bindless fields are appended; the toon path does not read them.
    CHECK(offsetof(renderer::MaterialUniforms, texture_indices) == 400);
    CHECK(offsetof(renderer::MaterialUniforms, bindless_params) == 416);
    // The lightmap lane is the final append: UV transform followed by per-draw parameters.
    CHECK(offsetof(renderer::MaterialUniforms, lightmap_uv_transform) == 432);
    CHECK(offsetof(renderer::MaterialUniforms, lightmap_params) == 448);

    const renderer::MaterialUniforms defaults;
    CHECK(defaults.toon_params.x > 0.0f);
    CHECK(defaults.toon_shadow_tint.x > 0.0f);
    CHECK(defaults.toon_skin_tint.w == 0.0f);
    // A material that never authors a coat IOR keeps the exact dielectric default in pbr.frag.
    CHECK(defaults.clearcoat_ior == 0.0f);
    // Shadow-banding lives in the reserved toon_shadow_tint.w slot and the packed
    // hair/eye modes live in bindless_params.z. Both default to 0: the pre-NPR shader
    // path (no banding, no style modes) is bit-identical for an unauthored material.
    CHECK(defaults.toon_shadow_tint.w == 0.0f);
    CHECK(defaults.bindless_params[2] == 0u);
    CHECK(defaults.bindless_params[3] == 0u);
}

TEST_CASE(toon_shader_permutation) {
    // Toon occupies bit 3 of the fragment permutation; skinning moved to bit 4 so the skinned
    // vertex module can still be selected independently.
    CHECK(renderer::ShaderPermutationToon == (1u << 3));
    CHECK(renderer::ShaderPermutationSkinned == (1u << 4));

    CHECK(renderer::shader_permutation(renderer::MaterialFlagToon) ==
          renderer::ShaderPermutationToon);
    CHECK(renderer::shader_permutation(renderer::MaterialFlagHair) ==
          renderer::ShaderPermutationToon);
    CHECK(renderer::shader_permutation(renderer::MaterialFlagSkin) ==
          renderer::ShaderPermutationToon);

    const u32 combined = renderer::MaterialFlagAlphaMask | renderer::MaterialFlagNormalMap |
                         renderer::MaterialFlagDoubleSided | renderer::MaterialFlagToon;
    CHECK(renderer::shader_permutation(combined) ==
          (renderer::ShaderPermutationAlphaMask | renderer::ShaderPermutationNormalMap |
           renderer::ShaderPermutationDoubleSided | renderer::ShaderPermutationToon));

    // PBR stays on permutations 0-7: no toon bit leaks in from unrelated flags.
    CHECK(renderer::shader_permutation(renderer::MaterialFlagOcclusion |
                                       renderer::MaterialFlagEmissive) == 0u);
}
