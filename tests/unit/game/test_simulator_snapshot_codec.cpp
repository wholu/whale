// Binary codec for the full simulator snapshot aggregate. The interesting
// assertions are the negative ones: a truncated or corrupted blob must be
// rejected, and a partial snapshot must not resurrect absent subsystems.

#include "test_framework.h"
#include "whale/game/SaveGame.h"
#include "whale/game/SimulatorSnapshotCodec.h"

#include <cstring>
#include <limits>
#include <vector>

using namespace whale;
using namespace whale::game;

namespace {

SimulatorSnapshot full_snapshot() {
    SimulatorSnapshot s;

    physics::BodySnapshot body;
    body.user_data = 700;
    body.state.position = {1.0f, 2.0f, 3.0f};
    body.state.rotation = Quat{0.0f, 0.0f, 0.0f, 1.0f};
    body.state.linear_velocity = {4.0f, 5.0f, 6.0f};
    body.state.angular_velocity = {0.1f, 0.2f, 0.3f};
    body.state.motion = physics::MotionType::Dynamic;
    body.state.active = true;
    body.state.mass = 12.5f;
    s.physics.bodies.push_back(body);

    physics::JointSnapshot joint;
    joint.user_data = 701;
    joint.state.type = physics::JointType::Hinge;
    joint.state.alive = true;
    joint.state.enabled = false;
    joint.state.broken = true;
    joint.state.value = 0.75f;
    joint.state.linear_impulse = 1.25f;
    joint.state.angular_impulse = 2.5f;
    joint.state.force = 3.75f;
    joint.state.torque = 4.5f;
    s.physics.joints.push_back(joint);
    s.has_physics = true;

    s.animation.clip = 3;
    s.animation.clip_time = 0.4f;
    s.animation.speed = 1.5f;
    s.animation.time_scale = 0.8f;
    s.animation.paused = true;
    s.animation.has_state_machine = true;
    s.animation.state = 2;
    s.animation.state_elapsed = 0.25f;
    s.animation.state_initialized = true;
    s.has_animation = true;

    navigation::NavPath path;
    path.points.push_back({0.0f, 0.0f, 0.0f});
    path.points.push_back({2.0f, 0.0f, 0.0f});
    path.status = navigation::NavPathStatus::Success;
    s.navigation.path = path;
    s.navigation.velocity = {1.0f, 0.0f, 0.0f};
    s.navigation.waypoint = 1;
    s.navigation.status = navigation::AgentStatus::Following;
    s.has_navigation = true;

    s.rng_state = 0xDEADBEEFCAFEF00Dull;
    s.has_rng = true;
    return s;
}

bool same_vec3(const Vec3& a, const Vec3& b) noexcept {
    return a.x == b.x && a.y == b.y && a.z == b.z;
}
bool same_quat(const Quat& a, const Quat& b) noexcept {
    return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
}

void check_equal(const SimulatorSnapshot& a, const SimulatorSnapshot& b) {
    CHECK(a.has_physics == b.has_physics);
    CHECK(a.has_animation == b.has_animation);
    CHECK(a.has_navigation == b.has_navigation);
    CHECK(a.has_rng == b.has_rng);
    REQUIRE(a.physics.bodies.size() == b.physics.bodies.size());
    REQUIRE(a.physics.joints.size() == b.physics.joints.size());
    for (usize i = 0; i < a.physics.bodies.size(); ++i) {
        const auto& x = a.physics.bodies[i].state;
        const auto& y = b.physics.bodies[i].state;
        CHECK(a.physics.bodies[i].user_data == b.physics.bodies[i].user_data);
        CHECK(same_vec3(x.position, y.position));
        CHECK(same_quat(x.rotation, y.rotation));
        CHECK(same_vec3(x.linear_velocity, y.linear_velocity));
        CHECK(same_vec3(x.angular_velocity, y.angular_velocity));
        CHECK(x.motion == y.motion);
        CHECK(x.active == y.active);
        CHECK_NEAR(x.mass, y.mass, 0.0f);
    }
    for (usize i = 0; i < a.physics.joints.size(); ++i) {
        const auto& x = a.physics.joints[i].state;
        const auto& y = b.physics.joints[i].state;
        CHECK(a.physics.joints[i].user_data == b.physics.joints[i].user_data);
        CHECK(x.type == y.type);
        CHECK(x.alive == y.alive);
        CHECK(x.enabled == y.enabled);
        CHECK(x.broken == y.broken);
        CHECK_NEAR(x.value, y.value, 0.0f);
        CHECK_NEAR(x.linear_impulse, y.linear_impulse, 0.0f);
        CHECK_NEAR(x.angular_impulse, y.angular_impulse, 0.0f);
        CHECK_NEAR(x.force, y.force, 0.0f);
        CHECK_NEAR(x.torque, y.torque, 0.0f);
    }
    CHECK(a.animation.clip == b.animation.clip);
    CHECK_NEAR(a.animation.clip_time, b.animation.clip_time, 0.0f);
    CHECK_NEAR(a.animation.speed, b.animation.speed, 0.0f);
    CHECK_NEAR(a.animation.time_scale, b.animation.time_scale, 0.0f);
    CHECK(a.animation.paused == b.animation.paused);
    CHECK(a.animation.has_state_machine == b.animation.has_state_machine);
    CHECK(a.animation.state == b.animation.state);
    CHECK_NEAR(a.animation.state_elapsed, b.animation.state_elapsed, 0.0f);
    CHECK(a.animation.state_initialized == b.animation.state_initialized);
    REQUIRE(a.navigation.path.points.size() == b.navigation.path.points.size());
    for (usize i = 0; i < a.navigation.path.points.size(); ++i) {
        CHECK(same_vec3(a.navigation.path.points[i], b.navigation.path.points[i]));
    }
    CHECK(same_vec3(a.navigation.velocity, b.navigation.velocity));
    CHECK(a.navigation.waypoint == b.navigation.waypoint);
    CHECK(a.navigation.path.status == b.navigation.path.status);
    CHECK(a.navigation.status == b.navigation.status);
    CHECK(a.rng_state == b.rng_state);
}

} // namespace

TEST_CASE(simulator_snapshot_codec_round_trips_all_subsystems) {
    const auto original = full_snapshot();
    const auto bytes = encode_simulator_snapshot(original);
    REQUIRE(!bytes.empty());
    const auto decoded = decode_simulator_snapshot(bytes);
    REQUIRE(decoded.has_value());
    check_equal(original, *decoded);
}

TEST_CASE(simulator_snapshot_codec_round_trips_partial_and_empty) {
    SimulatorSnapshot rng_only;
    rng_only.rng_state = 42u;
    rng_only.has_rng = true;
    const auto bytes = encode_simulator_snapshot(rng_only);
    REQUIRE(!bytes.empty());
    const auto decoded = decode_simulator_snapshot(bytes);
    REQUIRE(decoded.has_value());
    CHECK(decoded->has_rng);
    CHECK(decoded->rng_state == 42u);
    CHECK(!decoded->has_physics);
    CHECK(!decoded->has_animation);
    CHECK(!decoded->has_navigation);

    SimulatorSnapshot empty;
    const auto empty_bytes = encode_simulator_snapshot(empty);
    REQUIRE(!empty_bytes.empty());
    const auto empty_decoded = decode_simulator_snapshot(empty_bytes);
    REQUIRE(empty_decoded.has_value());
    CHECK(empty_decoded->empty());
}

TEST_CASE(simulator_snapshot_codec_rejects_corruption) {
    const auto bytes = encode_simulator_snapshot(full_snapshot());
    REQUIRE(!bytes.empty());

    std::vector<u8> flipped = bytes;
    flipped[flipped.size() / 2u] ^= 0x20u;
    CHECK(!decode_simulator_snapshot(flipped).has_value());

    CHECK(!decode_simulator_snapshot(std::span<const u8>(bytes.data(), bytes.size() - 1u)).has_value());
    CHECK(!decode_simulator_snapshot(std::span<const u8>()).has_value());

    std::vector<u8> bad_magic = bytes;
    bad_magic[0] ^= 0xFFu;
    CHECK(!decode_simulator_snapshot(bad_magic).has_value());
}

TEST_CASE(simulator_snapshot_codec_rejects_non_finite_state) {
    SimulatorSnapshot bad;
    bad.rng_state = 1u;
    bad.has_rng = true;
    physics::BodySnapshot body;
    body.state.position = {std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f};
    bad.physics.bodies.push_back(body);
    bad.has_physics = true;
    CHECK(encode_simulator_snapshot(bad).empty());
}

TEST_CASE(simulator_snapshot_codec_hex_round_trip) {
    const auto bytes = encode_simulator_snapshot(full_snapshot());
    REQUIRE(!bytes.empty());
    const std::string text = hex_encode(bytes);
    CHECK(text.size() == bytes.size() * 2u);
    const auto decoded_bytes = hex_decode(text);
    REQUIRE(decoded_bytes.has_value());
    CHECK(*decoded_bytes == bytes);
    CHECK(hex_decode("0").has_value() == false);
    CHECK(!hex_decode("zz").has_value());
}

TEST_CASE(save_game_embeds_simulator_snapshot_round_trip) {
    SaveGame save;
    save.tick_count = 123u;
    save.content_id = "whale.test.snapshot-save/1";
    REQUIRE(save.attach_simulator_snapshot(full_snapshot()));
    CHECK(!save.simulator_snapshot_blob.empty());

    const std::string text = save.to_json();
    SaveGame loaded;
    std::string error;
    REQUIRE(loaded.load_text(text, &error));
    CHECK(loaded.tick_count == 123u);
    CHECK(loaded.content_id == save.content_id);
    CHECK(loaded.simulator_snapshot_blob == save.simulator_snapshot_blob);
    const auto extracted = loaded.extract_simulator_snapshot();
    REQUIRE(extracted.has_value());
    check_equal(full_snapshot(), *extracted);

    // A progress-only save has no snapshot to extract.
    SaveGame progress_only;
    CHECK(!progress_only.extract_simulator_snapshot().has_value());

    // Garbage bytes decode to nullopt without mutating the document.
    loaded.simulator_snapshot_blob.assign({0xDE, 0xAD, 0xBE, 0xEF});
    CHECK(!loaded.extract_simulator_snapshot().has_value());
    CHECK(loaded.tick_count == 123u);
}

TEST_CASE(save_game_v4_migrates_without_a_snapshot) {
    SaveGame save;
    save.tick_count = 7u;
    REQUIRE(save.attach_simulator_snapshot(full_snapshot()));
    std::string text = save.to_json();
    // Rewrite the document as v4 (pre-snapshot) and strip the new field.
    const auto version_key = text.find("\"version\"");
    REQUIRE(version_key != std::string::npos);
    const auto version_digit = text.find('5', version_key);
    REQUIRE(version_digit != std::string::npos);
    text.replace(version_digit, 1, "4");
    const auto schema_pos = text.find("whale.save/5");
    REQUIRE(schema_pos != std::string::npos);
    text.replace(schema_pos, 12, "whale.save/4");
    const auto blob_pos = text.find("\"simulator_snapshot\":");
    REQUIRE(blob_pos != std::string::npos);
    const auto comma = text.find(',', blob_pos);
    REQUIRE(comma != std::string::npos);
    text.erase(blob_pos, comma - blob_pos + 1u);
    // The checksum covers the payload we just edited; drop it so load_text
    // accepts the hand-crafted v4 document (v1/v2-style no-checksum path).
    const auto checksum_pos = text.find("\"checksum\":");
    REQUIRE(checksum_pos != std::string::npos);
    const auto before_checksum = text.rfind(',', checksum_pos);
    REQUIRE(before_checksum != std::string::npos);
    text.erase(before_checksum);
    text.push_back('}');

    SaveGame migrated;
    SaveLoadInfo info;
    std::string error;
    REQUIRE(migrated.load_text(text, &error, &info));
    CHECK(info.source_version == 4u);
    CHECK(info.migrated());
    CHECK(migrated.tick_count == 7u);
    CHECK(migrated.simulator_snapshot_blob.empty());
    CHECK(!migrated.extract_simulator_snapshot().has_value());
}
