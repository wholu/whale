#include "whale/renderer/Material.h"
#include "whale/renderer/StyleProfile.h"
#include "test_framework.h"
#include "test_paths.h"

#include <array>
#include <cstring>
#include <filesystem>
#include <string>

using namespace whale;

namespace {

[[nodiscard]] const renderer::StyleProfile& builtin(const char* name) {
    const renderer::StyleProfile* profile = renderer::find_builtin_style_profile(name);
    CHECK(profile != nullptr);
    static const renderer::StyleProfile fallback;
    return profile != nullptr ? *profile : fallback;
}

[[nodiscard]] bool contains(const std::string& text, const char* needle) {
    return text.find(needle) != std::string::npos;
}

} // namespace

TEST_CASE(style_profile_round_trip) {
    for (const renderer::StyleProfile& profile : renderer::builtin_style_profiles()) {
        const std::string serialized = renderer::serialize_style_profile(profile);
        renderer::StyleProfile parsed;
        std::string error;
        REQUIRE(renderer::parse_style_profile(serialized, parsed, &error));
        CHECK(error.empty());
        CHECK(parsed.name == profile.name);
        CHECK(parsed.shading_model == profile.shading_model);
        CHECK(parsed.tonemap == profile.tonemap);
        CHECK(parsed.material_features == profile.material_features);
        CHECK(parsed.outline_enabled == profile.outline_enabled);
        CHECK(renderer::serialize_style_profile(parsed) == serialized);
        for (usize index = 0; index < profile.toon_ramp.size(); ++index) {
            CHECK_NEAR(parsed.toon_ramp[index], profile.toon_ramp[index], 1.0e-6);
        }
    }
}

TEST_CASE(style_profile_file_round_trip) {
    const std::filesystem::path path =
        test::process_temp_directory("whale_style_profile_round_trip") / "style.whalestyle";
    const renderer::StyleProfile& hybrid = builtin("hybrid");
    std::string error;
    REQUIRE(renderer::save_style_profile(path, hybrid, &error));
    renderer::StyleProfile loaded;
    REQUIRE(renderer::load_style_profile(path, loaded, &error));
    CHECK(renderer::serialize_style_profile(loaded) == renderer::serialize_style_profile(hybrid));
    std::error_code ignored;
    std::filesystem::remove(path, ignored);

    renderer::StyleProfile by_name;
    REQUIRE(renderer::load_style_profile_or_builtin("anime", by_name, &error));
    CHECK(by_name.name == "anime");
}

TEST_CASE(style_profile_version_rejection) {
    renderer::StyleProfile profile;
    std::string error;
    CHECK(!renderer::parse_style_profile("version=3\nname=future\n", profile, &error));
    CHECK(contains(error, "version"));

    error.clear();
    CHECK(!renderer::parse_style_profile("name=missing_version\n", profile, &error));
    CHECK(contains(error, "version"));
}

TEST_CASE(style_profile_range_rejection) {
    renderer::StyleProfile profile;
    std::string error;
    CHECK(!renderer::parse_style_profile("version=1\noutline_width=999\n", profile, &error));
    CHECK(contains(error, "outline_width"));

    error.clear();
    CHECK(!renderer::parse_style_profile("version=1\nshading_model=toon\n", profile, &error));
    CHECK(contains(error, "material_features"));

    error.clear();
    CHECK(!renderer::parse_style_profile("version=1\nbogus_key=1\n", profile, &error));
    CHECK(contains(error, "unknown key"));

    error.clear();
    CHECK(!renderer::parse_style_profile("version=1\nname=a\nname=b\n", profile, &error));
    CHECK(contains(error, "duplicate"));
}

TEST_CASE(style_profile_ramp_monotonicity) {
    renderer::StyleProfile profile;
    std::string error;
    const char* plateau = "version=1\nramp=0.10,0.10,0.30,0.30,0.55,0.80,0.80,1.00\n";
    CHECK(renderer::parse_style_profile(plateau, profile, &error));

    error.clear();
    const char* reversed = "version=1\nramp=0.10,0.40,0.30,0.30,0.55,0.80,0.80,1.00\n";
    CHECK(!renderer::parse_style_profile(reversed, profile, &error));
    CHECK(contains(error, "monotonic"));
}

TEST_CASE(style_profile_anime_vs_realistic_resolve) {
    const renderer::StyleProfile& anime = builtin("anime");
    const renderer::StyleProfile& realistic = builtin("realistic");
    const renderer::StyleProfileUniforms anime_uniforms = renderer::resolve_style_profile(anime);
    const renderer::StyleProfileUniforms realistic_uniforms = renderer::resolve_style_profile(realistic);

    CHECK(anime_uniforms.shading_model == renderer::ShadingModel::Toon);
    CHECK(realistic_uniforms.shading_model == renderer::ShadingModel::Pbr);
    CHECK(anime_uniforms.tonemap != realistic_uniforms.tonemap);
    CHECK(anime_uniforms.outline_enabled);
    CHECK(!realistic_uniforms.outline_enabled);
    CHECK(anime_uniforms.outline_width != realistic_uniforms.outline_width);
    CHECK(anime_uniforms.toon_ramp[2] != realistic_uniforms.toon_ramp[2]);
    CHECK(anime_uniforms.hash != realistic_uniforms.hash);
}

TEST_CASE(style_profile_hybrid_combines_ramp_and_specular) {
    const renderer::StyleProfileUniforms hybrid = renderer::resolve_style_profile(builtin("hybrid"));
    CHECK(hybrid.shading_model == renderer::ShadingModel::Hybrid);
    CHECK(hybrid.material_flags == (static_cast<u32>(renderer::StyleMaterialToon) |
                                    static_cast<u32>(renderer::StyleMaterialPbrSpecular)));
    CHECK((hybrid.material_flags & static_cast<u32>(renderer::StyleMaterialToon)) != 0u);
    CHECK((hybrid.material_flags & static_cast<u32>(renderer::StyleMaterialPbrSpecular)) != 0u);
    CHECK(hybrid.outline_enabled);

    // The profile mask is directly usable as MaterialUniforms::flags.
    CHECK(static_cast<u32>(renderer::StyleMaterialToon) == renderer::MaterialFlagToon);
    CHECK(static_cast<u32>(renderer::StyleMaterialPbrSpecular) == renderer::MaterialFlagToonPbrSpecular);
    CHECK(static_cast<u32>(renderer::StyleMaterialHair) == renderer::MaterialFlagHair);
    CHECK(static_cast<u32>(renderer::StyleMaterialSkin) == renderer::MaterialFlagSkin);
    CHECK(static_cast<u32>(renderer::StyleMaterialEye) == renderer::MaterialFlagEye);
}

TEST_CASE(style_profile_hash_stability) {
    const renderer::StyleProfile& anime = builtin("anime");
    const u32 first = renderer::style_profile_hash(anime);
    CHECK(first == renderer::style_profile_hash(anime));

    renderer::StyleProfile parsed;
    std::string error;
    REQUIRE(renderer::parse_style_profile(renderer::serialize_style_profile(anime), parsed, &error));
    CHECK(renderer::style_profile_hash(parsed) == first);

    CHECK(first != renderer::style_profile_hash(builtin("hybrid")));
    CHECK(renderer::resolve_style_profile(anime).hash == first);
}

TEST_CASE(style_profile_toggle_changes_only_owned_uniforms) {
    renderer::StyleProfile anime = builtin("anime");
    const renderer::StyleProfileUniforms before = renderer::resolve_style_profile(anime);

    anime.outline_enabled = false;
    anime.outline_width = 1.0f;
    anime.outline_depth_threshold = 0.20f;
    anime.outline_normal_threshold = 0.70f;
    const renderer::StyleProfileUniforms after = renderer::resolve_style_profile(anime);

    CHECK(before.outline_enabled);
    CHECK(!after.outline_enabled);
    CHECK(before.outline_width != after.outline_width);
    CHECK(before.outline_depth_threshold != after.outline_depth_threshold);
    CHECK(before.outline_normal_threshold != after.outline_normal_threshold);

    // Everything outside the outline block is untouched.
    CHECK(before.tonemap == after.tonemap);
    CHECK_NEAR(before.exposure, after.exposure, 0.0);
    CHECK_NEAR(before.white_point, after.white_point, 0.0);
    CHECK_NEAR(before.grade_saturation, after.grade_saturation, 0.0);
    CHECK(before.shading_model == after.shading_model);
    CHECK(before.material_flags == after.material_flags);
    CHECK(before.toon_ramp == after.toon_ramp);
    CHECK(before.hash != after.hash);
}

TEST_CASE(style_profile_controller_rejects_invalid) {
    renderer::StyleProfileController controller;
    renderer::StyleProfile invalid = builtin("anime");
    invalid.outline_width = 1000.0f;
    std::string error;
    CHECK(!controller.set(invalid, &error));
    CHECK(!error.empty());
    CHECK(!controller.active());

    CHECK(controller.set_builtin("hybrid", &error));
    CHECK(controller.active());
    CHECK(controller.profile().name == "hybrid");
    CHECK(controller.uniforms().hash == renderer::style_profile_hash(controller.profile()));
}
