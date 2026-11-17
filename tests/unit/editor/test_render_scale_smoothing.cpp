#include "whale/game/Interpolation.h"
#include "whale/game/SaveGame.h"
#include "whale/math/Mat4.h"
#include "test_framework.h"

#include <cmath>
#include <cstring>
#include <initializer_list>
#include <optional>

using namespace whale;
using namespace whale::game;

namespace {

// Restores the process-wide gate and zeroes its counters on both ends of every
// case so a scenario observes only its own decisions.
struct GateGuard {
    explicit GateGuard(bool enabled) : previous_(render_scale_error_smoothing_enabled()) {
        reset_scale_error_stats();
        set_render_scale_error_smoothing_enabled(enabled);
        reset_scale_error_stats();
    }
    ~GateGuard() {
        set_render_scale_error_smoothing_enabled(previous_);
        reset_scale_error_stats();
    }
    GateGuard(const GateGuard&) = delete;
    GateGuard& operator=(const GateGuard&) = delete;

private:
    bool previous_;
};

bool near(f32 actual, f32 expected, f32 epsilon = 1.0e-4f) {
    return std::fabs(actual - expected) <= epsilon;
}

bool same_matrix(const Mat4& a, const Mat4& b) {
    return std::memcmp(a.m, b.m, sizeof(a.m)) == 0;
}

bool near_matrix(const Mat4& a, const Mat4& b, f32 epsilon = 1.0e-4f) {
    for (u32 i = 0; i < 16; ++i) {
        if (!near(a.m[i], b.m[i], epsilon)) {
            return false;
        }
    }
    return true;
}

bool finite_matrix(const Mat4& value) {
    for (u32 i = 0; i < 16; ++i) {
        if (!std::isfinite(value.m[i])) {
            return false;
        }
    }
    return true;
}

Mat4 trs(const Vec3& position, const Quat& rotation, const Vec3& scale) {
    return compose_trs(position, rotation, scale);
}

} // namespace

TEST_CASE(render_scale_gate_off_parity) {
    GateGuard guard(false);

    const Quat rotation = Quat::from_axis_angle(Vec3::unit_y(), 0.45f);
    const Mat4 previous = trs({1.0f, 2.0f, 3.0f}, rotation, {1.0f, 2.0f, 3.0f});
    const Mat4 current = trs({4.0f, 5.0f, 6.0f}, rotation, {2.0f, 3.0f, 4.0f});

    ScaleErrorState state;
    for (const f32 alpha : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
        const Mat4 legacy = interpolate_transform(previous, current, alpha);
        const Mat4 shipped = interpolate_transform(previous, current, alpha, state);
        CHECK(same_matrix(legacy, shipped));
    }
    CHECK(!state.initialized);
    CHECK(!state.live);
    CHECK(same_matrix(state.world, Mat4::identity()));

    // The pure helpers keep their unsigned (v1) meaning while the gate is off.
    const Vec3 scale = matrix_scale(current);
    CHECK(near(scale.x, 2.0f));
    CHECK(near(scale.y, 3.0f));
    CHECK(near(scale.z, 4.0f));

    const ScaleErrorStats stats = scale_error_stats();
    CHECK(stats.errors_started == 0);
    CHECK(stats.fades_kept == 0);
    CHECK(stats.negligible_skips == 0);
    CHECK(stats.snaps == 0);
}

TEST_CASE(render_scale_corrected_to_zero_fades_additively) {
    GateGuard guard(true);

    const Quat rotation = Quat::from_axis_angle(Vec3::unit_y(), 0.6f);
    const Mat4 previous = trs({0.0f, 0.0f, 0.0f}, rotation, {2.0f, 2.0f, 2.0f});
    const Mat4 current = trs({0.0f, 0.0f, 0.0f}, rotation, {0.0f, 0.0f, 0.0f});

    ScaleErrorState state;
    const Mat4 early = interpolate_transform(previous, current, 0.25f, state);
    const Vec3 early_scale = matrix_scale(early);
    CHECK(near(early_scale.x, 1.5f)); // 0 + 2 * (1 - 0.25)
    CHECK(near(early_scale.y, 1.5f));
    CHECK(near(early_scale.z, 1.5f));
    // A collapsed current column must not snap the rotation to identity.
    CHECK(std::fabs(rotation.dot(rotation_from_transform(early))) > 0.999f);

    const Mat4 late = interpolate_transform(previous, current, 0.75f, state);
    CHECK(near(matrix_scale(late).x, 0.5f));
    CHECK(near(matrix_scale(late).y, 0.5f));
    CHECK(near(matrix_scale(late).z, 0.5f));

    const Mat4 landed = interpolate_transform(previous, current, 1.0f, state);
    CHECK(near(matrix_scale(landed).x, 0.0f));
    CHECK(near(matrix_scale(landed).y, 0.0f));
    CHECK(near(matrix_scale(landed).z, 0.0f));

    CHECK(state.live);
    CHECK(near(state.error.x, 2.0f));
    CHECK(scale_error_stats().errors_started == 1);
    CHECK(scale_error_stats().snaps == 0);
}

TEST_CASE(render_scale_negligible_and_keep_fade_decisions) {
    GateGuard guard(true);

    const Quat rotation = Quat::identity();
    const Vec3 position{};
    const Mat4 previous = trs(position, rotation, {1.0f, 1.0f, 1.0f});
    const Mat4 current = trs(position, rotation, {0.8f, 0.8f, 0.8f});

    ScaleErrorState state;
    (void)interpolate_transform(previous, current, 0.5f, state);
    const Vec3 error_before = state.error;
    CHECK(near(error_before.x, 0.2f));
    CHECK(scale_error_stats().errors_started == 1);

    // Sub-MinErrorScale jump: no restart, the existing fade stays authoritative.
    const Mat4 tiny_jump = trs(position, rotation,
                               {0.8f - kMinErrorScale * 0.5f, 0.8f - kMinErrorScale * 0.5f,
                                0.8f - kMinErrorScale * 0.5f});
    (void)interpolate_transform(current, tiny_jump, 0.5f, state);
    CHECK(state.live);
    CHECK(state.error.x == error_before.x);
    CHECK(state.error.y == error_before.y);
    CHECK(state.error.z == error_before.z);
    CHECK(scale_error_stats().errors_started == 1);
    CHECK(scale_error_stats().negligible_skips == 1);
    CHECK(scale_error_stats().fades_kept == 1);

    // Above MinErrorScale but below the live fade: still no restart.
    const Mat4 smaller_jump = trs(position, rotation, {0.75f, 0.75f, 0.75f});
    (void)interpolate_transform(tiny_jump, smaller_jump, 0.5f, state);
    CHECK(state.error.x == error_before.x);
    CHECK(scale_error_stats().errors_started == 1);
    CHECK(scale_error_stats().fades_kept == 2);
}

TEST_CASE(render_scale_snap_publishes_target_and_clears) {
    GateGuard guard(true);

    const Quat rotation = Quat::identity();
    const Vec3 position{};
    ScaleErrorState parent;
    parent.live = true;
    parent.error = {0.2f, 0.0f, 0.0f};
    parent.world = trs({1.0f, 0.0f, 0.0f}, rotation, {1.0f, 1.0f, 1.0f});
    ScaleErrorState child;
    child.parent = &parent;

    const Mat4 previous = trs(position, rotation, {1.0f, 1.0f, 1.0f});
    const Mat4 current = trs(position, rotation, {0.8f, 0.8f, 0.8f});
    (void)interpolate_transform(previous, current, 0.5f, child);
    CHECK(child.live);
    CHECK(child.parent == &parent);

    // A jump larger than the snap threshold publishes the target scale at
    // every alpha, and drops both the error and the follower composition.
    const Mat4 jump_target = trs(position, rotation, {5.0f, 5.0f, 5.0f});
    const Mat4 snapped = interpolate_transform(current, jump_target, 0.5f, child);
    const Vec3 snapped_scale = matrix_scale(snapped);
    CHECK(near(snapped_scale.x, 5.0f));
    CHECK(near(snapped_scale.y, 5.0f));
    CHECK(near(snapped_scale.z, 5.0f));
    CHECK(!child.live);
    CHECK(child.error.x == 0.0f);
    CHECK(child.error.y == 0.0f);
    CHECK(child.error.z == 0.0f);
    // A snap clears the live error but keeps the follower link pointer; the
    // chain composition ignores a non-live parent.
    CHECK(scale_error_stats().snaps == 1);

    // Live landing requires ALL three sources to be null.
    ScaleErrorState landed;
    (void)interpolate_transform(previous, current, 0.5f, landed);
    landed.parent = &parent;
    CHECK(landed.live);
    scale_error_land(&previous, nullptr, nullptr, landed);
    CHECK(landed.live);
    CHECK(landed.parent == &parent);
    scale_error_land(nullptr, nullptr, nullptr, landed);
    CHECK(!landed.live);
    CHECK(landed.parent == nullptr);
    CHECK(same_matrix(landed.world, Mat4::identity()));
    CHECK(scale_error_stats().snaps == 2);
}

TEST_CASE(render_scale_sign_preserving_decode) {
    GateGuard guard(true);

    const Quat rotation = Quat::from_axis_angle(Vec3::unit_y(), 0.6f);
    const Vec3 position{4.0f, 0.0f, -2.0f};
    const Mat4 previous = trs(position, rotation, {-1.0f, 2.0f, 3.0f});
    const Mat4 current = trs(position, rotation, {-1.5f, 2.0f, 3.0f});

    CHECK(matrix_scale(previous).x < 0.0f);
    CHECK(matrix_scale(current).x < 0.0f);

    ScaleErrorState state;
    const Mat4 mid = interpolate_transform(previous, current, 0.5f, state);
    const Vec3 mid_scale = matrix_scale(mid);
    CHECK(mid_scale.x < 0.0f);
    CHECK(near(mid_scale.x, -1.25f)); // -1.5 + 0.5 * (1 - 0.5)
    CHECK(near(mid_scale.y, 2.0f));
    CHECK(near(mid_scale.z, 3.0f));

    const Mat4 endpoint = interpolate_transform(previous, current, 1.0f, state);
    CHECK(matrix_scale(endpoint).x < 0.0f);
    CHECK(near(matrix_scale(endpoint).x, -1.5f));

    // Signed decode + compose round-trips the mirrored matrix at the endpoint.
    const Mat4 rebuilt = trs(position, rotation_from_transform(current), matrix_scale(current));
    CHECK(near_matrix(rebuilt, current));
}

TEST_CASE(render_scale_follower_chain_composition) {
    GateGuard guard(true);

    const Quat rotation = Quat::identity();
    ScaleErrorState grandparent;
    grandparent.world = trs({1.0f, 0.0f, 0.0f}, rotation, {2.0f, 1.0f, 1.0f});
    ScaleErrorState parent;
    parent.world = trs({0.0f, 1.0f, 0.0f}, rotation, {1.0f, 3.0f, 1.0f});
    parent.parent = &grandparent;
    parent.live = true; // a parent with a live error still contributes its scale
    parent.error = {0.2f, 0.0f, 0.0f};
    ScaleErrorState child;
    child.world = trs({0.0f, 0.0f, 1.0f}, rotation, {1.0f, 1.0f, 4.0f});
    child.parent = &parent;

    const Mat4 local = Mat4::translation({10.0f, 0.0f, 0.0f});
    const Mat4 expected = grandparent.world * parent.world * child.world * local;

    u32 depth = 99;
    const Mat4 composed = compose_scale_error_chain(local, &child, &depth);
    // Depth counts every composed link: child, parent and grandparent.
    CHECK(depth == 3u);
    CHECK(near_matrix(composed, expected));

    // A corrupt/cyclic chain is bounded, never traversed indefinitely.
    grandparent.parent = &grandparent;
    depth = 0;
    const Mat4 corrupt = compose_scale_error_chain(local, &child, &depth);
    CHECK(depth == kMaxScaleErrorChainDepth);
    CHECK(finite_matrix(corrupt));

    // Gate OFF is a pure pass-through even if a link were installed.
    set_render_scale_error_smoothing_enabled(false);
    depth = 99;
    CHECK(same_matrix(compose_scale_error_chain(local, &child, &depth), local));
    CHECK(depth == 0);
}

TEST_CASE(render_scale_save_and_abi_orthogonality) {
    GateGuard guard(true);

    const ScaleErrorStats before = scale_error_stats();

    SaveGame save;
    save.tick_count = 12345;
    save.player_position = {1.25f, 0.05f, -7.5f};
    save.player_yaw = 0.375f;
    save.play_time_seconds = 91.5;
    save.world_seed = 777;
    save.checkpoint = "courtyard";
    save.content_id = "whale-pbr";
    save.world_state_hash = 0xABCDEF0123456789ull;

    const std::string json = save.to_json();
    SaveGame loaded;
    std::string error;
    CHECK(loaded.load_text(json, &error));
    CHECK(error.empty());
    CHECK(loaded.tick_count == save.tick_count);
    CHECK(near(loaded.player_position.x, save.player_position.x));
    CHECK(near(loaded.player_position.z, save.player_position.z));
    CHECK(near(loaded.player_yaw, save.player_yaw));
    CHECK(loaded.world_seed == save.world_seed);
    CHECK(loaded.checkpoint == save.checkpoint);
    CHECK(loaded.content_id == save.content_id);
    CHECK(loaded.world_state_hash == save.world_state_hash);
    CHECK(loaded.to_json() == json);

    DeterministicRng rng(4242);
    (void)rng.next_u64();
    const SimulatorSnapshot snapshot =
        SimulatorSnapshot::capture(nullptr, nullptr, nullptr, nullptr, &rng);
    CHECK(snapshot.has_rng);
    CHECK(!snapshot.has_physics);
    CHECK(!snapshot.has_animation);
    CHECK(!snapshot.has_navigation);
    CHECK(save.attach_simulator_snapshot(snapshot));
    const std::optional<SimulatorSnapshot> decoded = save.extract_simulator_snapshot();
    CHECK(decoded.has_value());
    CHECK(decoded->rng_state == snapshot.rng_state);
    CHECK(decoded->subsystem_count() == 1);

    // Enabling the render guard neither bumps its counters nor changes the
    // serialized representation (no new member reaches a save document).
    const ScaleErrorStats after = scale_error_stats();
    CHECK(after.errors_started == before.errors_started);
    CHECK(after.fades_kept == before.fades_kept);
    CHECK(after.negligible_skips == before.negligible_skips);
    CHECK(after.snaps == before.snaps);
    CHECK(render_scale_error_smoothing_enabled());
}
