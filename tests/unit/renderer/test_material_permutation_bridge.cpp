#include "whale/material/MaterialPermutation.h"
#include "whale/renderer/Material.h"
#include "test_framework.h"

using namespace whale;

// The fixed uber-shader and the graph compiler must agree on the fragment permutation bits.
TEST_CASE(material_permutation_bridge_matches_the_uber_shader) {
    for (u32 flags = 0; flags < (1u << 17); ++flags) {
        CHECK(renderer::shader_permutation(flags) == material::uber_shader_permutation(flags));
    }

    CHECK(static_cast<u32>(material::UberFlagAlphaMask) ==
          static_cast<u32>(renderer::MaterialFlagAlphaMask));
    CHECK(static_cast<u32>(material::UberFlagDoubleSided) ==
          static_cast<u32>(renderer::MaterialFlagDoubleSided));
    CHECK(static_cast<u32>(material::UberFlagNormalMap) ==
          static_cast<u32>(renderer::MaterialFlagNormalMap));
    CHECK(static_cast<u32>(material::UberFlagEmissive) ==
          static_cast<u32>(renderer::MaterialFlagEmissive));
    CHECK(static_cast<u32>(material::UberFlagOcclusion) ==
          static_cast<u32>(renderer::MaterialFlagOcclusion));
    CHECK(static_cast<u32>(material::UberFlagNoShadow) ==
          static_cast<u32>(renderer::MaterialFlagNoShadow));
    CHECK(static_cast<u32>(material::UberFlagToon) ==
          static_cast<u32>(renderer::MaterialFlagToon));
    CHECK(static_cast<u32>(material::UberFlagHair) ==
          static_cast<u32>(renderer::MaterialFlagHair));
    CHECK(static_cast<u32>(material::UberFlagSkin) ==
          static_cast<u32>(renderer::MaterialFlagSkin));
    CHECK(static_cast<u32>(material::UberFlagLayeredCoverageMask) ==
          static_cast<u32>(renderer::MaterialFlagLayeredCoverageMask));
    CHECK(static_cast<u32>(material::UberFlagEye) ==
          static_cast<u32>(renderer::MaterialFlagEye));
    CHECK(static_cast<u32>(material::UberFlagUnlit) ==
          static_cast<u32>(renderer::MaterialFlagUnlit));
    CHECK(static_cast<u32>(material::UberFlagToonPbrSpecular) ==
          static_cast<u32>(renderer::MaterialFlagToonPbrSpecular));
    CHECK(static_cast<u32>(material::UberFlagClearcoat) ==
          static_cast<u32>(renderer::MaterialFlagClearcoat));
    CHECK(static_cast<u32>(material::UberFlagSheen) ==
          static_cast<u32>(renderer::MaterialFlagSheen));
    CHECK(static_cast<u32>(material::UberFlagAnisotropy) ==
          static_cast<u32>(renderer::MaterialFlagAnisotropy));
    CHECK(static_cast<u32>(material::UberFlagTransmission) ==
          static_cast<u32>(renderer::MaterialFlagTransmission));

    CHECK(static_cast<u32>(material::UberPermutationAlphaMask) ==
          static_cast<u32>(renderer::ShaderPermutationAlphaMask));
    CHECK(static_cast<u32>(material::UberPermutationNormalMap) ==
          static_cast<u32>(renderer::ShaderPermutationNormalMap));
    CHECK(static_cast<u32>(material::UberPermutationDoubleSided) ==
          static_cast<u32>(renderer::ShaderPermutationDoubleSided));
    CHECK(static_cast<u32>(material::UberPermutationToon) ==
          static_cast<u32>(renderer::ShaderPermutationToon));
    CHECK(static_cast<u32>(material::UberPermutationSkinned) ==
          static_cast<u32>(renderer::ShaderPermutationSkinned));
    CHECK(static_cast<u32>(material::UberPermutationClearcoat) ==
          static_cast<u32>(renderer::ShaderPermutationClearcoat));
    CHECK(static_cast<u32>(material::UberPermutationSheen) ==
          static_cast<u32>(renderer::ShaderPermutationSheen));
    CHECK(static_cast<u32>(material::UberPermutationAnisotropy) ==
          static_cast<u32>(renderer::ShaderPermutationAnisotropy));
    CHECK(static_cast<u32>(material::UberPermutationTransmission) ==
          static_cast<u32>(renderer::ShaderPermutationTransmission));
}
