#include "whale/particles/EmitterAsset.h"
#include "test_framework.h"
#include "unit/particles/particle_test_utils.h"

#include <string>
#include <vector>

using namespace whale;
using namespace whale::particles;

namespace {

EmitterAsset populated_asset() {
    EmitterAsset asset;
    asset.name = "round.trip";
    asset.duration = 2.5f;
    asset.looping = false;
    asset.start_delay = 0.25f;
    asset.emission_rate = ScalarRange{10.0f, 20.0f};
    asset.emission_rate.curve_enabled = true;
    asset.emission_rate.curve.keys() = {{0.0f, 1.0f, 0.0f, 0.0f}, {1.0f, 0.5f, 0.0f, 0.0f}};
    asset.bursts = {
        ParticleBurst{0.0f, 1u, 3u, 2u, 0.5f},
        ParticleBurst{1.5f, 4u, 4u, 1u, 0.0f},
    };
    asset.max_particles = 123u;
    asset.lifetime = ScalarRange{0.5f, 2.0f};
    asset.initial_speed = ScalarRange{0.0f, 5.0f};
    asset.initial_size = ScalarRange{0.1f, 0.4f};
    asset.rotation = ScalarRange{-180.0f, 180.0f};
    asset.angular_velocity = ScalarRange{-90.0f, 90.0f};
    asset.gravity = Vec3{0.0f, -3.0f, 1.0f};
    asset.drag = 0.5f;
    asset.shape = EmissionShape::Cone;
    asset.direction = Vec3{1.0f, 0.0f, 0.0f};
    asset.shape_extents = Vec3{0.1f, 0.2f, 0.3f};
    asset.shape_radius = 1.5f;
    asset.cone_angle_deg = 30.0f;
    asset.spread_deg = 10.0f;
    asset.size_over_life.keys() = {
        {0.0f, 0.0f, 0.0f, 1.0f}, {0.5f, 1.0f, 0.0f, 0.0f}, {1.0f, 0.2f, -1.0f, 0.0f}};
    asset.color_over_life.keys() = {
        {0.0f, Vec4{1.0f, 0.9f, 0.8f, 1.0f}},
        {1.0f, Vec4{0.2f, 0.1f, 0.0f, 0.0f}},
    };
    asset.tint = Vec4{1.0f, 2.0f, 3.0f, 4.0f};
    asset.render_mode = ParticleRenderMode::Mesh;
    asset.mesh = 7u;
    asset.material = 3u;
    asset.sort_mode = ParticleSortMode::FrontToBack;
    asset.cull_distance = 42.0f;
    asset.priority = 5u;
    asset.random_seed = 0xDEADBEEFCAFEF00Dull;
    return asset;
}

} // namespace

TEST_CASE(particle_asset_defaults_validate) {
    EmitterAsset asset = particle_test::point_emitter();
    std::string error;
    CHECK(validate_emitter_asset(asset, &error));
    CHECK(error.empty());
    CHECK(asset.max_particles == 1000u);
    CHECK_NEAR(asset.lifetime.max, 10.0, 1.0e-6);
}

TEST_CASE(particle_asset_validation_rejects_bad_values) {
    std::string error;

    EmitterAsset asset = particle_test::point_emitter();
    asset.max_particles = 0u;
    CHECK(!validate_emitter_asset(asset, &error));
    CHECK(!error.empty());

    asset = particle_test::point_emitter();
    asset.lifetime = ScalarRange{0.0f, 1.0f};
    CHECK(!validate_emitter_asset(asset));

    asset = particle_test::point_emitter();
    asset.emission_rate.min = -1.0f;
    CHECK(!validate_emitter_asset(asset));

    asset = particle_test::point_emitter();
    asset.direction = Vec3::zero();
    CHECK(!validate_emitter_asset(asset));

    asset = particle_test::point_emitter();
    asset.cone_angle_deg = 181.0f;
    CHECK(!validate_emitter_asset(asset));

    asset = particle_test::point_emitter();
    asset.drag = -1.0f;
    CHECK(!validate_emitter_asset(asset));

    asset = particle_test::point_emitter();
    asset.bursts = {ParticleBurst{0.0f, 1u, 2u, 3u, 0.0f}};
    CHECK(!validate_emitter_asset(asset));

    asset = particle_test::point_emitter();
    asset.render_mode = ParticleRenderMode::Mesh;
    asset.mesh = 0u;
    CHECK(!validate_emitter_asset(asset));

    asset = particle_test::point_emitter();
    asset.size_over_life.keys() = {{0.0f, -1.0f, 0.0f, 0.0f}};
    CHECK(!validate_emitter_asset(asset));

    asset = particle_test::point_emitter();
    asset.color_over_life.keys() = {{0.5f, Vec4{1.0f, 1.0f, 1.0f, 1.0f}},
                                    {0.2f, Vec4{1.0f, 1.0f, 1.0f, 1.0f}}};
    CHECK(!validate_emitter_asset(asset));

    asset = particle_test::point_emitter();
    asset.name.assign(5000u, 'x');
    CHECK(!validate_emitter_asset(asset));
}

TEST_CASE(particle_asset_round_trip) {
    EmitterAsset asset = populated_asset();
    normalize_emitter_asset(asset);
    std::string error;
    REQUIRE(validate_emitter_asset(asset, &error));

    const std::vector<u8> bytes = encode_emitter_asset(asset);
    REQUIRE(bytes.size() > 12u);
    CHECK(bytes[0] == 'W');
    CHECK(bytes[1] == 'H');
    CHECK(bytes[2] == 'L');
    CHECK(bytes[3] == 'E'); // WHLE: emitter stopped sharing WHLP with the WHLPAK prefix

    EmitterAsset decoded;
    REQUIRE(decode_emitter_asset(bytes, decoded, &error));
    CHECK(decoded == asset);
    CHECK(decoded.name == "round.trip");
    CHECK(decoded.bursts.size() == 2u);
    CHECK(decoded.render_mode == ParticleRenderMode::Mesh);
}

TEST_CASE(particle_asset_decode_rejects_malformed_input) {
    EmitterAsset asset = populated_asset();
    normalize_emitter_asset(asset);
    std::vector<u8> bytes = encode_emitter_asset(asset);
    EmitterAsset decoded;
    std::string error;

    std::vector<u8> bad_magic = bytes;
    bad_magic[0] = 'X';
    CHECK(!decode_emitter_asset(bad_magic, decoded, &error));
    CHECK(!error.empty());

    std::vector<u8> bad_version = bytes;
    bad_version[4] = 9u;
    CHECK(!decode_emitter_asset(bad_version, decoded, &error));

    std::vector<u8> bad_minor = bytes;
    bad_minor[6] = static_cast<u8>(particles::kEmitterAssetMinor + 1u);
    CHECK(!decode_emitter_asset(bad_minor, decoded, &error));

    std::vector<u8> truncated = bytes;
    truncated.resize(truncated.size() - 3u);
    CHECK(!decode_emitter_asset(truncated, decoded, &error));

    std::vector<u8> bad_size = bytes;
    bad_size[8] = 0xFFu;
    CHECK(!decode_emitter_asset(bad_size, decoded, &error));

    CHECK(!decode_emitter_asset(std::span<const u8>{}, decoded, &error));
}

TEST_CASE(particle_asset_normalize_sorts_authored_data) {
    EmitterAsset asset = particle_test::point_emitter();
    asset.bursts = {ParticleBurst{2.0f, 1u, 1u, 1u, 0.0f},
                    ParticleBurst{0.5f, 1u, 1u, 1u, 0.0f}};
    asset.size_over_life.keys() = {{1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}};
    asset.color_over_life.keys() = {{0.75f, Vec4{0.0f, 0.0f, 0.0f, 1.0f}},
                                    {0.25f, Vec4{1.0f, 1.0f, 1.0f, 1.0f}}};

    CHECK(!validate_emitter_asset(asset));
    normalize_emitter_asset(asset);
    std::string error;
    CHECK(validate_emitter_asset(asset, &error));
    REQUIRE(asset.bursts.size() == 2u);
    CHECK_NEAR(asset.bursts[0].time, 0.5, 1.0e-6);
    CHECK_NEAR(asset.bursts[1].time, 2.0, 1.0e-6);
    REQUIRE(asset.size_over_life.size() == 2u);
    CHECK_NEAR(asset.size_over_life.keys()[0].time, 0.0, 1.0e-6);
    CHECK_NEAR(asset.color_over_life.keys()[0].time, 0.25, 1.0e-6);
}

TEST_CASE(particle_asset_enum_names) {
    CHECK(std::string(emission_shape_name(EmissionShape::Point)) == "Point");
    CHECK(std::string(emission_shape_name(EmissionShape::Sphere)) == "Sphere");
    CHECK(std::string(emission_shape_name(EmissionShape::Hemisphere)) == "Hemisphere");
    CHECK(std::string(emission_shape_name(EmissionShape::Box)) == "Box");
    CHECK(std::string(emission_shape_name(EmissionShape::Cone)) == "Cone");
    CHECK(std::string(emission_shape_name(EmissionShape::Circle)) == "Circle");
    CHECK(std::string(particle_render_mode_name(ParticleRenderMode::Billboard)) == "Billboard");
    CHECK(std::string(particle_render_mode_name(ParticleRenderMode::Mesh)) == "Mesh");
    CHECK(std::string(particle_sort_mode_name(ParticleSortMode::BackToFront)) == "BackToFront");
    CHECK(std::string(particle_sort_mode_name(ParticleSortMode::FrontToBack)) == "FrontToBack");
    CHECK(std::string(particle_sort_mode_name(ParticleSortMode::None)) == "None");
    CHECK(std::string(particle_sort_mode_name(ParticleSortMode::ByMaterial)) == "ByMaterial");
}
