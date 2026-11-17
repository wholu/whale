#include "whale/renderer/OutlineEdge.h"
#include "whale/renderer/StyleProfile.h"
#include "test_framework.h"

#include <array>
#include <cmath>
#include <string>
#include <vector>

using namespace whale;

namespace {

[[nodiscard]] std::array<Vec3, 9> flat_plane(f32 spacing = 1.0f) {
    std::array<Vec3, 9> p{};
    const f32 xs[9] = {-1.0f, 0.0f, 1.0f, -1.0f, 0.0f, 1.0f, -1.0f, 0.0f, 1.0f};
    const f32 ys[9] = {-1.0f, -1.0f, -1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f};
    for (usize index = 0; index < p.size(); ++index) {
        p[index] = {xs[index] * spacing, ys[index] * spacing, 0.0f};
    }
    return p;
}

} // namespace

TEST_CASE(outline_mode_names_and_parse) {
    CHECK(renderer::outline_mode_name(renderer::OutlineMode::Off) == "off");
    CHECK(renderer::outline_mode_name(renderer::OutlineMode::Depth) == "depth");
    CHECK(renderer::outline_mode_name(renderer::OutlineMode::Stencil) == "stencil");
    CHECK(renderer::outline_mode_name(renderer::OutlineMode::Both) == "both");

    renderer::OutlineMode mode = renderer::OutlineMode::Off;
    CHECK(renderer::parse_outline_mode("depth", mode));
    CHECK(mode == renderer::OutlineMode::Depth);
    CHECK(renderer::parse_outline_mode("stencil", mode));
    CHECK(mode == renderer::OutlineMode::Stencil);
    CHECK(renderer::parse_outline_mode("both", mode));
    CHECK(mode == renderer::OutlineMode::Both);
    CHECK(!renderer::parse_outline_mode("sobel", mode));
}

TEST_CASE(outline_linear_depth_matches_projection) {
    CHECK_NEAR(renderer::outline_linear_depth(0.0f, 0.1f, 200.0f), 0.1f, 1.0e-5);
    const f32 almost_far = renderer::outline_linear_depth(0.9999f, 0.1f, 200.0f);
    CHECK(almost_far > 100.0f);
    CHECK(almost_far < 200.0f);
    CHECK(renderer::outline_linear_depth(0.5f, 0.1f, 200.0f) < almost_far);
    // A raw 1.0 is the cleared background, matching the shader's 1e6 sentinel.
    CHECK_NEAR(renderer::outline_linear_depth(1.0f, 0.1f, 200.0f), 1.0e6f, 0.0);
}

TEST_CASE(outline_depth_edge_detects_discontinuity_not_slope) {
    std::array<f32, 9> flat{};
    flat.fill(10.0f);
    CHECK_NEAR(renderer::outline_depth_edge_value(flat), 0.0f, 1.0e-6);

    // A continuous slope is still a plane for the second derivative.
    for (usize index = 0; index < flat.size(); ++index) {
        flat[index] = 10.0f + static_cast<f32>(index % 3u);
    }
    CHECK_NEAR(renderer::outline_depth_edge_value(flat), 0.0f, 1.0e-5);

    std::array<f32, 9> step{};
    step.fill(10.0f);
    step[5] = 20.0f;
    CHECK(renderer::outline_depth_edge_value(step) > 0.5f);
}

TEST_CASE(outline_normal_edge_detects_crease) {
    const std::array<Vec3, 9> plane = flat_plane();
    CHECK_NEAR(renderer::outline_normal_edge_value(plane), 0.0f, 1.0e-6);

    std::array<Vec3, 9> crease = plane;
    crease[5].z = 1.0f; // right neighbour lifts out of the plane
    const f32 value = renderer::outline_normal_edge_value(crease);
    CHECK(value > 0.2f);
    CHECK(value < 0.4f);

    std::array<f32, 9> depths{};
    depths.fill(10.0f);
    CHECK(!renderer::outline_is_edge(depths, plane, 0.05f, 0.0f));
    CHECK(renderer::outline_is_edge(depths, crease, 0.05f, 0.2f));
    // Threshold 0 keeps the legacy depth-only decision, even for a crease.
    CHECK(!renderer::outline_is_edge(depths, crease, 0.05f, 0.0f));
}

TEST_CASE(outline_mask_dilation_chebyshev) {
    constexpr u32 width = 5;
    constexpr u32 height = 5;
    std::vector<u8> mask(width * height, 0u);
    mask[2u * width + 2u] = 1u;

    const std::vector<u8> radius_one =
        renderer::dilate_outline_mask(mask, width, height, 1u);
    CHECK(radius_one.size() == mask.size());
    CHECK(radius_one[2u * width + 2u] == 0u); // inside the object is never painted
    CHECK(radius_one[1u * width + 1u] == 255u);
    CHECK(radius_one[1u * width + 3u] == 255u);
    CHECK(radius_one[3u * width + 1u] == 255u);
    CHECK(radius_one[3u * width + 3u] == 255u);
    CHECK(radius_one[0u * width + 0u] == 0u);

    const std::vector<u8> radius_two =
        renderer::dilate_outline_mask(mask, width, height, 2u);
    CHECK(radius_two[0u * width + 0u] == 255u);
    CHECK(radius_two[4u * width + 4u] == 255u);
    CHECK(radius_two[2u * width + 2u] == 0u);

    const std::vector<u8> disabled = renderer::dilate_outline_mask(mask, width, height, 0u);
    CHECK(disabled[1u * width + 1u] == 0u);
}

TEST_CASE(outline_shadow_banding_quantizes) {
    // banding 0 is the legacy path: no change at all.
    CHECK_NEAR(renderer::toon_shadow_band(0.62f, 0.0f, 4.0f), 0.62f, 0.0);
    CHECK_NEAR(renderer::toon_shadow_band(1.0f, 0.0f, 4.0f), 1.0f, 0.0);
    // Hard four-band quantization.
    CHECK_NEAR(renderer::toon_shadow_band(0.62f, 1.0f, 4.0f), 0.5f, 1.0e-6);
    CHECK_NEAR(renderer::toon_shadow_band(0.24f, 1.0f, 4.0f), 0.0f, 1.0e-6);
    CHECK_NEAR(renderer::toon_shadow_band(1.0f, 1.0f, 4.0f), 1.0f, 1.0e-6);
    // Partial banding is a blend, monotone between the smooth and stepped values.
    CHECK_NEAR(renderer::toon_shadow_band(0.62f, 0.5f, 4.0f), 0.56f, 1.0e-6);
    CHECK(renderer::toon_shadow_band(0.62f, 0.35f, 4.0f) < 0.62f);
    CHECK(renderer::toon_shadow_band(0.62f, 0.35f, 4.0f) > 0.5f);
}

TEST_CASE(style_profile_outline_mode_round_trip) {
    for (const renderer::StyleProfile& profile : renderer::builtin_style_profiles()) {
        const std::string text = renderer::serialize_style_profile(profile);
        renderer::StyleProfile parsed;
        std::string error;
        REQUIRE(renderer::parse_style_profile(text, parsed, &error));
        CHECK(parsed.outline_mode == profile.outline_mode);
        CHECK(parsed.version == profile.version);
        CHECK(renderer::serialize_style_profile(parsed) == text);
    }
}

TEST_CASE(style_profile_builtin_outline_modes) {
    const renderer::StyleProfile& anime = *renderer::find_builtin_style_profile("anime");
    const renderer::StyleProfile& realistic = *renderer::find_builtin_style_profile("realistic");
    const renderer::StyleProfile& hybrid = *renderer::find_builtin_style_profile("hybrid");
    CHECK(anime.outline_mode == renderer::OutlineMode::Both);
    CHECK(realistic.outline_mode == renderer::OutlineMode::Off);
    CHECK(hybrid.outline_mode == renderer::OutlineMode::Stencil);

    const renderer::StyleProfileUniforms resolved = renderer::resolve_style_profile(anime);
    CHECK(resolved.outline_mode == renderer::OutlineMode::Both);
    CHECK(renderer::resolve_style_profile(realistic).outline_mode ==
          renderer::OutlineMode::Off);
}

TEST_CASE(style_profile_v1_outline_mode_is_derived) {
    renderer::StyleProfile parsed;
    std::string error;
    REQUIRE(renderer::parse_style_profile(
        "version=1\nname=legacy-on\noutline=on\noutline_width=2.0\n", parsed, &error));
    CHECK(parsed.version == renderer::kStyleProfileVersion);
    CHECK(parsed.outline_mode == renderer::OutlineMode::Depth);
    CHECK(renderer::serialize_style_profile(parsed).find("outline_mode=depth") !=
          std::string::npos);

    error.clear();
    REQUIRE(renderer::parse_style_profile(
        "version=1\nname=legacy-off\noutline=off\n", parsed, &error));
    CHECK(parsed.outline_mode == renderer::OutlineMode::Off);

    error.clear();
    CHECK(!renderer::parse_style_profile(
        "version=1\nname=bad\noutline=on\noutline_mode=off\n", parsed, &error));
    CHECK(!error.empty());
}

TEST_CASE(style_profile_outline_off_parity) {
    // A default profile keeps the pre-outline path: disabled, mode off, normal term off.
    const renderer::StyleProfile defaults;
    const renderer::StyleProfileUniforms resolved = renderer::resolve_style_profile(defaults);
    CHECK(!resolved.outline_enabled);
    CHECK(resolved.outline_mode == renderer::OutlineMode::Off);
    CHECK_NEAR(resolved.outline_normal_threshold, 0.35f, 0.0);
    CHECK(defaults.version == renderer::kStyleProfileVersion);
}
