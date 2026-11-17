// CPU contract tests for the IES LM-63 lane: parsing, angle interpolation, Type A remapping,
// horizontal symmetry, the normalized atlas, half-float packing, and the Lux/cluster slot wiring.
// No device is required.

#include "cluster/ClusterGrid.h"
#include "whale/renderer/IesAtlas.h"
#include "whale/renderer/IesProfile.h"
#include "lux/Lux.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::renderer;
using namespace whale::renderer::ies;

namespace {

constexpr f32 kTolerance = 1.0e-4f;

const char* kMinimal = R"(IESNA:LM-63-2002
[TEST] minimal profile
TILT=NONE
1 1000 1 3 2 1 2 0 0 0 1 1 10
0 45 90
0 90
100 50 10
200 100 20
END
)";

std::string with_banner(const std::string& banner, const std::string& body) {
    return banner + "\n" + body;
}

const char* kBody = R"([TEST] body
TILT=NONE
1 1000 1 2 2 1 2 0 0 0 1 1 10
0 90
0 90
10 20
30 40
)";

} // namespace

TEST_CASE(ies_parse_minimal_profile) {
    const ParseResult result = parse_ies(kMinimal);
    REQUIRE(result.ok());
    CHECK(result.profile.version == Version::V2002);
    CHECK(result.profile.photometric_type == PhotometricType::TypeC);
    CHECK(result.profile.light_count == 1u);
    CHECK(result.profile.unit_type == 2u);
    CHECK(result.profile.vertical_count() == 3u);
    CHECK(result.profile.horizontal_count() == 2u);
    CHECK(result.profile.candela.size() == 6u);

    // Horizontal-major: candela[horizontal * vertical_count + vertical].
    CHECK_NEAR(result.profile.candela[0], 100.0f, kTolerance);
    CHECK_NEAR(result.profile.candela[1], 50.0f, kTolerance);
    CHECK_NEAR(result.profile.candela[2], 10.0f, kTolerance);
    CHECK_NEAR(result.profile.candela[3], 200.0f, kTolerance);
    CHECK_NEAR(result.profile.candela[5], 20.0f, kTolerance);
    CHECK_NEAR(result.profile.peak_candela, 200.0f, kTolerance);
    CHECK_NEAR(result.profile.brightness(), 200.0f, kTolerance);

    CHECK_NEAR(result.profile.sample(0.0f, 0.0f), 100.0f, kTolerance);
    CHECK_NEAR(result.profile.sample(0.0f, 90.0f), 200.0f, kTolerance);
    CHECK_NEAR(result.profile.sample(45.0f, 0.0f), 50.0f, kTolerance);
    CHECK_NEAR(result.profile.sample(90.0f, 90.0f), 20.0f, kTolerance);
}

TEST_CASE(ies_versions_are_detected) {
    const std::string body = kBody;
    CHECK(parse_ies(with_banner("IESNA:LM-63-1986", body)).profile.version == Version::V1986);
    CHECK(parse_ies(with_banner("iesna91", body)).profile.version == Version::V1991);
    CHECK(parse_ies(with_banner("IESNA:LM-63-1995", body)).profile.version == Version::V1995);
    CHECK(parse_ies(with_banner("IESNA:LM-63-2002", body)).profile.version == Version::V2002);
    // A file with no banner is the 1986 revision and is scanned from byte zero.
    CHECK(parse_ies(body).profile.version == Version::V1986);
}

TEST_CASE(ies_candela_multiplier_is_applied) {
    const char* text = R"(IESNA91
TILT=NONE
2 2500 2.5 2 1 1 1 0 0 0 1 1 20
0 90
0
10 20
)";
    const ParseResult result = parse_ies(text);
    REQUIRE(result.ok());
    CHECK(result.profile.light_count == 2u);
    CHECK(result.profile.unit_type == 1u);
    CHECK_NEAR(result.profile.candela[0], 25.0f, kTolerance);
    CHECK_NEAR(result.profile.candela[1], 50.0f, kTolerance);
    CHECK_NEAR(result.profile.peak_candela, 50.0f, kTolerance);
    CHECK_NEAR(result.profile.sample(0.0f, 0.0f), 25.0f, kTolerance);
}

TEST_CASE(ies_rejects_unsupported_tilt) {
    std::string text = kMinimal;
    const std::size_t position = text.find("TILT=NONE");
    REQUIRE(position != std::string::npos);
    text.replace(position, 9, "TILT=INCLUDE");
    const ParseResult result = parse_ies(text);
    CHECK(result.error == ParseError::UnsupportedTilt);
    CHECK(result.message.find("TILT") != std::string::npos);
}

TEST_CASE(ies_rejects_missing_header) {
    const ParseResult result = parse_ies("IESNA91\n1 1000 1 2 2 1 2 0 0 0 1 1 10\n");
    CHECK(result.error == ParseError::MissingHeader);
}

TEST_CASE(ies_rejects_unsorted_angles) {
    const char* text = R"(IESNA91
TILT=NONE
1 1000 1 3 1 1 2 0 0 0 1 1 10
0 90 45
0
10 20 30
)";
    const ParseResult result = parse_ies(text);
    CHECK(result.error == ParseError::AngleOrder);
}

TEST_CASE(ies_rejects_negative_candela_multiplier) {
    const char* text = R"(IESNA91
TILT=NONE
1 1000 -1 2 1 1 2 0 0 0 1 1 10
0 90
0
10 20
)";
    const ParseResult result = parse_ies(text);
    CHECK(result.error == ParseError::HeaderParameter);
}

TEST_CASE(ies_accepts_optional_end_and_rejects_trailing_content) {
    const std::string with_end = kMinimal;
    CHECK(parse_ies(with_end).ok());

    std::string without_end = kMinimal;
    const std::size_t end_position = without_end.rfind("END");
    REQUIRE(end_position != std::string::npos);
    without_end.erase(end_position);
    CHECK(parse_ies(without_end).ok());

    std::string trailing = kMinimal;
    trailing += "junk\n";
    const ParseResult result = parse_ies(trailing);
    CHECK(result.error == ParseError::TrailingContent);
}

TEST_CASE(ies_horizontal_symmetry_maps_the_quadrants) {
    const ParseResult result = parse_ies(kMinimal);
    REQUIRE(result.ok());
    // A [0, 90] table is symmetric per quadrant: 180 maps back to 0, 270 to 90.
    CHECK_NEAR(result.profile.sample(0.0f, 180.0f), 100.0f, kTolerance);
    CHECK_NEAR(result.profile.sample(0.0f, 270.0f), 200.0f, kTolerance);
    CHECK_NEAR(result.profile.sample(0.0f, 360.0f), 100.0f, kTolerance);
    // Bilateral tables that start at 90 map angles below the first sample across the plane.
    const char* text = R"(IESNA91
TILT=NONE
1 1000 1 1 3 1 2 0 0 0 1 1 10
90
90 180 270
10 20 30
)";
    const ParseResult bilateral = parse_ies(text);
    REQUIRE(bilateral.ok());
    CHECK_NEAR(bilateral.profile.sample(90.0f, 0.0f), 20.0f, kTolerance);
    CHECK_NEAR(bilateral.profile.sample(90.0f, 90.0f), 10.0f, kTolerance);
}

TEST_CASE(ies_type_a_is_remapped_to_the_internal_axes) {
    const char* text = R"(IESNA91
TILT=NONE
1 1000 1 2 3 3 2 0 0 0 1 1 10
0 90
-90 0 90
10 20
30 40
50 60
)";
    const ParseResult result = parse_ies(text);
    REQUIRE(result.ok());
    CHECK(result.profile.photometric_type == PhotometricType::TypeA);
    // Type A is reconstructed as X = cos(V), Y = sin(V)sin(H), Z = sin(V)cos(H). At the pole the
    // horizontal angle is singular, so these samples stay off V = 90.
    // V=45, H=0 -> (V=45, H=0): horizontal index 1, vertical index 0.5.
    CHECK_NEAR(result.profile.sample(45.0f, 0.0f), 35.0f, 1.0e-3f);
    // V=45, H=90 -> (V=0, H=-45): horizontal index 0.5, vertical index 0.
    CHECK_NEAR(result.profile.sample(45.0f, 90.0f), 20.0f, 1.0e-3f);
    // V=45, H=270 -> (V=0, H=+45): horizontal index 1.5, vertical index 0.
    CHECK_NEAR(result.profile.sample(45.0f, 270.0f), 40.0f, 1.0e-3f);
}

TEST_CASE(ies_profile_brightness_falls_back_and_black_profiles_bake_to_zero) {
    const char* text = R"(IESNA91
TILT=NONE
1 1000 1 2 1 1 2 0 0 0 1 1 10
0 90
0
0 0
)";
    const ParseResult result = parse_ies(text);
    REQUIRE(result.ok());
    CHECK(result.profile.peak_candela == 0.0f);
    CHECK_NEAR(result.profile.brightness(), 1000.0f, kTolerance);
    CHECK(result.profile.sample_normalized(0.5f, 0.5f) == 0.0f);

    const std::array<Profile, 1> profiles = {result.profile};
    AtlasImage atlas;
    REQUIRE(compose_atlas(profiles, atlas));
    CHECK_NEAR(sample_atlas(atlas, 1, 0.0f, 0.0f), 0.0f, kTolerance);
}

TEST_CASE(ies_direction_mapping_matches_the_shader_contract) {
    const Vec3 down{0.0f, -1.0f, 0.0f};
    const Vec3 tangent = profile_tangent(down);
    CHECK_NEAR(dot(tangent, tangent), 1.0f, kTolerance);
    CHECK_NEAR(dot(tangent, down), 0.0f, kTolerance);

    f32 u = 0.0f;
    f32 v = 0.0f;
    // Directly below a downlight: the vertical angle is zero (texture x = 0).
    REQUIRE(profile_uv(Vec3{0.0f, 1.0f, 0.0f}, down, u, v));
    CHECK_NEAR(u, 0.0f, kTolerance);
    // Horizon: half of the vertical range.
    REQUIRE(profile_uv(Vec3{0.0f, 0.0f, -1.0f}, down, u, v));
    CHECK_NEAR(u, 0.5f, kTolerance);
    CHECK_NEAR(v, 0.25f, kTolerance);
    // Direction opposite the travel axis: the vertical angle is 180 degrees.
    REQUIRE(profile_uv(Vec3{0.0f, -1.0f, 0.0f}, down, u, v));
    CHECK_NEAR(u, 1.0f, kTolerance);
    // A degenerate axis is rejected instead of producing NaNs.
    CHECK(!profile_uv(Vec3{0.0f, 1.0f, 0.0f}, Vec3::zero(), u, v));
}

TEST_CASE(ies_atlas_packs_profiles_into_one_based_cells) {
    const ParseResult first = parse_ies(kMinimal);
    REQUIRE(first.ok());
    const std::array<Profile, 2> profiles = {first.profile, first.profile};

    AtlasImage atlas;
    REQUIRE(compose_atlas(profiles, atlas));
    CHECK(atlas.valid());
    CHECK(atlas.width == kAtlasWidth);
    CHECK(atlas.height == kAtlasHeight);

    // 100 / 200 at the cell's vertical-zero, horizontal-zero texel.
    CHECK_NEAR(sample_atlas(atlas, 1, 0.0f, 0.0f), 0.5f, 1.0e-3f);
    // Vertical 90 degrees is 10 / 200 at the authored knot. The atlas stores 124 texels over the
    // 0..180-degree range, so a 0.5 lookup interpolates the two texels around 90 degrees and lands
    // slightly above the knot value; the tolerance covers that piecewise-linear error.
    CHECK_NEAR(sample_atlas(atlas, 1, 0.5f, 0.0f), 0.05f, 2.0e-3f);
    // Slot 2 is the next cell and holds an identical profile.
    CHECK_NEAR(sample_atlas(atlas, 2, 0.0f, 0.0f), 0.5f, 1.0e-3f);

    // The two-texel border replicates the edge, so a lookup at the cell edge cannot touch the
    // neighbouring cell.
    const usize border = (static_cast<usize>(0) * atlas.width + 0) * 4;
    CHECK_NEAR(half_to_float(atlas.texels[border]), 0.5f, 1.0e-3f);
    CHECK_NEAR(half_to_float(atlas.texels[border + 4]), 0.5f, 1.0e-3f);

    CHECK(sample_atlas(atlas, 0, 0.0f, 0.0f) == 0.0f);
    CHECK(sample_atlas(atlas, kAtlasCapacity + 1u, 0.0f, 0.0f) == 0.0f);
}

TEST_CASE(ies_atlas_rejects_overflow) {
    std::vector<Profile> profiles(kAtlasCapacity + 1u);
    AtlasImage atlas;
    CHECK(!compose_atlas(profiles, atlas));
}

TEST_CASE(ies_half_conversion_round_trips) {
    const std::array<f32, 8> values = {0.0f, -0.0f, 0.5f, -1.0f, 65504.0f, 1.0e-5f, 2.5e-3f, -0.125f};
    for (const f32 value : values) {
        const f32 decoded = half_to_float(float_to_half(value));
        // Binary16 has an 11-bit significand, so a round trip is exact only up to half an ulp.
        CHECK_NEAR(decoded, value, std::max(1.0e-7f, std::fabs(value) * 1.0e-3f));
    }
    CHECK(std::isinf(half_to_float(float_to_half(1.0e30f))));

    // Binary16 subnormals decode as mantissa * 2^-24. AutoExposure carried its own
    // copy of this conversion, and that copy was wrong here: it shifted the exponent
    // by one, so every subnormal decoded to half its value. The duplicate is gone and
    // this pins the shared encoder/decoder down.
    CHECK(half_to_float(static_cast<u16>(0x0001)) == std::ldexp(1.0f, -24));
    CHECK(half_to_float(static_cast<u16>(0x0200)) == std::ldexp(1.0f, -15));
    CHECK(half_to_float(static_cast<u16>(0x03FF)) == 1023.0f * std::ldexp(1.0f, -24));
    CHECK(half_to_float(static_cast<u16>(0x8001)) == -std::ldexp(1.0f, -24));
    for (u16 mantissa = 1; mantissa < 1024u; ++mantissa) {
        const f32 decoded = half_to_float(mantissa);
        CHECK(decoded == static_cast<f32>(mantissa) * std::ldexp(1.0f, -24));
        // Encoding a subnormal half back round-trips exactly.
        CHECK(float_to_half(decoded) == mantissa);
    }
}

TEST_CASE(ies_slot_is_packed_into_cluster_lights_and_the_lux_key) {
    const cluster::ClusterLight point =
        cluster::make_point_light(Vec3{1.0f, 2.0f, -3.0f}, 4.0f, Vec3::one(), 1.0f, 0u, 3u);
    CHECK(point.spot.w == 3.0f);

    const cluster::ClusterLight spot = cluster::make_spot_light(
        Vec3{0.0f, 0.0f, -5.0f}, Vec3{0.0f, 0.0f, -1.0f}, 8.0f, 0.2f, 0.4f, Vec3::one(), 1.0f, 0u, 7u);
    CHECK(spot.spot.w == 7.0f);

    lux::Light plain;
    plain.position = Vec3{0.0f, 1.0f, 0.0f};
    lux::Light profiled = plain;
    profiled.ies_profile = 2u;
    CHECK(lux::light_key(plain) != lux::light_key(profiled));
}
