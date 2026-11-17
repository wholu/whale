// CPU-oracle tests for the cloud-shadow temporal history-validity + anchor-shift depth
// reprojection opt-in. HEAD snapshot
// (VolumetricCloudRendering.cpp:2053-2088 and VolumetricCloud.usf MainShadowTemporalProcessCS),

// test_cloud_shadow_filter.cpp (that file is not edited).
//
// Honest deviations exercised here: Whale traces full-res, so the GPU new-data gate is structurally
// true; the CPU oracle models it with a per-texel mask. The anchor comes from CloudShadowFrame's
// look_at_m, not a the reference float4. Whale uses standard-Z (dummy depth 0) and km<->m (1000), not the reference's
// reversed-Z (dummy 1) and km<->cm (100000).

#include "whale/renderer/CloudShadow.h"
#include "whale/renderer/CloudShadowFilter.h"
#include "test_framework.h"

#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

using namespace whale;

namespace {

constexpr u32 kResolution = 8;

renderer::CloudLayerParams validity_layer() {
    renderer::CloudLayerParams layer;
    layer.planet_radius_km = 6360.0f;
    layer.bottom_altitude_km = 1.5f;
    layer.layer_height_km = 4.0f;
    layer.coverage = 1.0f;
    layer.density = 0.02f;
    layer.erosion = 0.0f;
    return layer;
}

renderer::CloudShadowSettings validity_settings() {
    renderer::CloudShadowSettings settings;
    settings.extent_km = 8.0f;
    settings.strength = 1.0f;
    settings.resolution = kResolution;
    settings.sample_count_scale = 1.0f;
    settings.horizon_sample_multiplier = 1.0f;
    settings.snap_km = 0.0f;
    settings.snap_to_pixel_grid = false;
    return settings;
}

renderer::CloudShadowFrame validity_frame() {
    return renderer::build_cloud_shadow_frame(Vec3{0.0f, 1000.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f},
                                              validity_layer(), validity_settings());
}

std::vector<renderer::CloudShadowTexel> make_history(u32 resolution = kResolution) {
    std::vector<renderer::CloudShadowTexel> map(static_cast<usize>(resolution) * resolution);
    for (u32 y = 0; y < resolution; ++y) {
        for (u32 x = 0; x < resolution; ++x) {
            renderer::CloudShadowTexel texel;
            texel.front_depth_km = 0.5f + static_cast<f32>(x) * 0.125f;
            texel.mean_extinction = 0.01f + static_cast<f32>(y) * 0.005f;
            texel.max_optical_depth = 1.0f + static_cast<f32>(x + y) * 0.1f;
            map[static_cast<usize>(y) * resolution + x] = texel;
        }
    }
    return map;
}

void seed(renderer::CloudShadowTemporalState& state, const renderer::CloudShadowFrame& frame,
          const std::vector<renderer::CloudShadowTexel>& history) {
    state.history = history;
    state.previous_frame = frame;
    state.valid = true;
}

// A unit light travel direction rotated by `degrees` away from straight down. The dot with
// direction_at_angle(0) is exactly cos(degrees) in f32, which makes the cut boundary testable.
Vec3 direction_at_angle(f32 degrees) {
    const f64 radians = static_cast<f64>(degrees) * 3.141592653589793 / 180.0;
    const f32 c = static_cast<f32>(std::cos(radians));
    const f32 s = static_cast<f32>(std::sin(radians));
    return Vec3{s, -c, 0.0f};
}

std::vector<u8> all_zero_mask(u32 resolution) {
    return std::vector<u8>(static_cast<usize>(resolution) * resolution, 0);
}

// Independent f64 re-derivation of the anchor depth rebase (the implementation under test uses the
// same unit contract: front depth km, light position metres, km<->m 1000 round trip).
f64 rebase_f64(f64 depth_km, const Vec3& prev_position, const Vec3& prev_direction,
               const Vec3& curr_position, const Vec3& curr_direction) {
    const f64 depth_m = depth_km * 1000.0;
    const f64 wx = static_cast<f64>(prev_position.x) + static_cast<f64>(prev_direction.x) * depth_m;
    const f64 wy = static_cast<f64>(prev_position.y) + static_cast<f64>(prev_direction.y) * depth_m;
    const f64 wz = static_cast<f64>(prev_position.z) + static_cast<f64>(prev_direction.z) * depth_m;
    return ((wx - static_cast<f64>(curr_position.x)) * static_cast<f64>(curr_direction.x) +
            (wy - static_cast<f64>(curr_position.y)) * static_cast<f64>(curr_direction.y) +
            (wz - static_cast<f64>(curr_position.z)) * static_cast<f64>(curr_direction.z)) /
           1000.0;
}

bool same_map(const std::vector<renderer::CloudShadowTexel>& a,
              const std::vector<renderer::CloudShadowTexel>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    return std::memcmp(a.data(), b.data(), a.size() * sizeof(renderer::CloudShadowTexel)) == 0;
}

// Runs one v2 blend on a fresh state so stats are isolated per sub-case.
struct RunResult {
    std::vector<renderer::CloudShadowTexel> output;
    renderer::CloudShadowTemporalStats stats;
};

RunResult run_blend(const renderer::CloudShadowFrame& prev,
                    const renderer::CloudShadowFrame& current,
                    const std::vector<renderer::CloudShadowTexel>& history,
                    const std::vector<renderer::CloudShadowTexel>& current_map, f32 weight,
                    renderer::CloudShadowTemporalValidity validity) {
    renderer::CloudShadowTemporalState state;
    seed(state, prev, history);
    RunResult result;
    result.output = renderer::blend_cloud_shadow_temporal(current, current_map, state, weight, validity);
    result.stats = state.stats;
    return result;
}

} // namespace

TEST_CASE(cloud_shadow_temporal_anchor_rebase_matches_f64_and_zero_shift_is_identity) {
    const renderer::CloudShadowFrame prev = validity_frame();
    const std::vector<renderer::CloudShadowTexel> history = make_history();
    std::vector<renderer::CloudShadowTexel> current = history;
    for (renderer::CloudShadowTexel& texel : current) {
        texel.front_depth_km = 9.0f;
        texel.mean_extinction = 0.0f;
        texel.max_optical_depth = 0.0f;
    }

    renderer::CloudShadowFrame moved = prev;
 // The anchor moved by 300 m (> 1 cm^2 epsilon) while the light rotated 2.86 deg (< 10 deg cut).
    moved.look_at_m = prev.look_at_m + Vec3{300.0f, 0.0f, 0.0f};
    moved.light_position_m = prev.light_position_m + Vec3{100.0f, 0.0f, -50.0f};
    moved.light_direction = direction_at_angle(2.86f);

    std::vector<u8> pure_history = all_zero_mask(kResolution);
    renderer::CloudShadowTemporalValidity validity;
    validity.enabled = true;
    validity.new_data_mask = pure_history;
    const RunResult rebased = run_blend(prev, moved, history, current, 0.5f, validity);
    REQUIRE(rebased.output.size() == history.size());
    CHECK(rebased.stats.rotation_cuts == 0);
    CHECK(rebased.stats.anchor_rebases == 1);
    CHECK(rebased.stats.invalid_history_frames == 0);
    for (u32 y = 0; y < kResolution; ++y) {
        for (u32 x = 0; x < kResolution; ++x) {
            const usize index = static_cast<usize>(y) * kResolution + x;
            const f64 expected = rebase_f64(history[index].front_depth_km, prev.light_position_m,
                                            prev.light_direction, moved.light_position_m,
                                            moved.light_direction);
            CHECK_NEAR(rebased.output[index].front_depth_km, static_cast<f32>(expected), 1.0e-4);
        }
    }

 // Zero shift (same anchor, position and direction) is the identity rebase.
    renderer::CloudShadowFrame stationary = prev;
    stationary.look_at_m = prev.look_at_m;
    stationary.light_position_m = prev.light_position_m;
    stationary.light_direction = prev.light_direction;
    const RunResult identity = run_blend(prev, stationary, history, current, 0.5f, validity);
    CHECK(identity.stats.anchor_rebases == 0);
    for (usize index = 0; index < history.size(); ++index) {
        CHECK_NEAR(identity.output[index].front_depth_km, history[index].front_depth_km, 1.0e-6);
    }
}

TEST_CASE(cloud_shadow_temporal_sub_epsilon_anchor_keeps_history_depth_with_small_rotation) {
    const renderer::CloudShadowFrame prev = validity_frame();
    const std::vector<renderer::CloudShadowTexel> history = make_history();
    std::vector<renderer::CloudShadowTexel> current = history;
    for (renderer::CloudShadowTexel& texel : current) {
        texel.front_depth_km = 4.0f;
        texel.mean_extinction = 0.0f;
        texel.max_optical_depth = 0.0f;
    }

    renderer::CloudShadowFrame slightly_moved = prev;
 // 0.005 m => squared distance 2.5e-5 < 1e-4 epsilon. A 5 degree rotation is below the cut.
    slightly_moved.look_at_m = prev.look_at_m + Vec3{0.005f, 0.0f, 0.0f};
    slightly_moved.light_direction = direction_at_angle(5.0f);

    std::vector<u8> pure_history = all_zero_mask(kResolution);
    renderer::CloudShadowTemporalValidity validity;
    validity.enabled = true;
    validity.new_data_mask = pure_history;
    const RunResult result = run_blend(prev, slightly_moved, history, current, 0.5f, validity);
    CHECK(result.stats.rotation_cuts == 0);
    CHECK(result.stats.anchor_rebases == 0);
    CHECK(result.stats.invalid_history_frames == 0);
    for (usize index = 0; index < history.size(); ++index) {
 // Pure history: the depth is untouched (no rebase) and the extinction is not blended.
        CHECK_NEAR(result.output[index].front_depth_km, history[index].front_depth_km, 1.0e-6);
        CHECK_NEAR(result.output[index].mean_extinction, history[index].mean_extinction, 1.0e-6);
        CHECK_NEAR(result.output[index].max_optical_depth, history[index].max_optical_depth,
                   1.0e-6);
    }
}

TEST_CASE(cloud_shadow_temporal_rotation_cut_threshold_and_exact_boundary) {
    const renderer::CloudShadowFrame prev = validity_frame();
    const std::vector<renderer::CloudShadowTexel> history = make_history();
    std::vector<renderer::CloudShadowTexel> current = history;
    for (renderer::CloudShadowTexel& texel : current) {
        texel.front_depth_km += 2.0f;
        texel.mean_extinction += 0.04f;
        texel.max_optical_depth += 0.4f;
    }
    renderer::CloudShadowTemporalValidity validity;
    validity.enabled = true; // empty mask => every texel has new data (full-res trace)

 // Just under 10 degrees: dot > cos(10 deg), so history stays valid and extinction blends.
    renderer::CloudShadowFrame under = prev;
    under.light_direction = direction_at_angle(9.9f);
    const RunResult below = run_blend(prev, under, history, current, 0.5f, validity);
    CHECK(below.stats.rotation_cuts == 0);
    CHECK_NEAR(below.output[0].mean_extinction,
               history[0].mean_extinction + 0.5f * (current[0].mean_extinction -
                                                    history[0].mean_extinction),
               1.0e-6);

 // Just over 10 degrees: dot < cos(10 deg), so the current trace is written unchanged.
    renderer::CloudShadowFrame over = prev;
    over.light_direction = direction_at_angle(10.1f);
    const RunResult above = run_blend(prev, over, history, current, 0.5f, validity);
    CHECK(above.stats.rotation_cuts == 1);
    CHECK(above.stats.invalid_history_frames == 1);
    CHECK(same_map(above.output, current));

 // Exact boundary: dot == threshold must NOT cut (the spec uses a strict `<`).
    const Vec3 boundary_direction = direction_at_angle(10.0f);
    const f32 boundary_cos = -boundary_direction.y; // dot(direction_at_angle(0), boundary)
    validity.rotation_cut_cos = boundary_cos;
    renderer::CloudShadowFrame boundary = prev;
    boundary.light_direction = boundary_direction;
    const RunResult exact = run_blend(prev, boundary, history, current, 0.5f, validity);
    CHECK(exact.stats.rotation_cuts == 0);
    CHECK_NEAR(exact.output[0].mean_extinction, below.output[0].mean_extinction, 1.0e-6);

 // The threshold is configurable: cos(5 deg) cuts a 7 degree rotation.
    validity.rotation_cut_cos = static_cast<f32>(std::cos(5.0 * 3.141592653589793 / 180.0));
    renderer::CloudShadowFrame custom = prev;
    custom.light_direction = direction_at_angle(7.0f);
    const RunResult configurable = run_blend(prev, custom, history, current, 0.5f, validity);
    CHECK(configurable.stats.rotation_cuts == 1);
    CHECK(same_map(configurable.output, current));
}

TEST_CASE(cloud_shadow_temporal_depth_never_filtered_after_rebase) {
    const renderer::CloudShadowFrame prev = validity_frame();
    const std::vector<renderer::CloudShadowTexel> history = make_history();
    std::vector<renderer::CloudShadowTexel> current = history;
    for (renderer::CloudShadowTexel& texel : current) {
        texel.front_depth_km = 7.0f;
    }

    renderer::CloudShadowFrame moved = prev;
    moved.look_at_m = prev.look_at_m + Vec3{1000.0f, 0.0f, 0.0f};
    moved.light_position_m = prev.light_position_m + Vec3{250.0f, 0.0f, 0.0f};
    moved.light_direction = direction_at_angle(4.0f);

    renderer::CloudShadowTemporalValidity validity;
    validity.enabled = true; // new data everywhere -> depth comes from the current trace
    const RunResult result = run_blend(prev, moved, history, current, 0.5f, validity);
    CHECK(result.stats.anchor_rebases == 1);
    for (usize index = 0; index < history.size(); ++index) {
        CHECK_NEAR(result.output[index].front_depth_km, current[index].front_depth_km, 1.0e-6);
        CHECK_NEAR(result.output[index].mean_extinction,
                   history[index].mean_extinction + 0.5f * (current[index].mean_extinction -
                                                            history[index].mean_extinction),
                   1.0e-6);
    }
 // Sanity: the rebase would have produced a different depth for at least one texel.
    const f64 sanity = rebase_f64(history[0].front_depth_km, prev.light_position_m,
                                  prev.light_direction, moved.light_position_m,
                                  moved.light_direction);
    CHECK(std::fabs(sanity - 7.0) > 1.0e-3);
}

TEST_CASE(cloud_shadow_temporal_new_data_gate_and_half_res_mapping) {
    const renderer::CloudShadowFrame prev = validity_frame();
    const std::vector<renderer::CloudShadowTexel> history = make_history();
    std::vector<renderer::CloudShadowTexel> current = history;
    for (renderer::CloudShadowTexel& texel : current) {
        texel.front_depth_km = 3.0f;
        texel.mean_extinction = 0.0f;
        texel.max_optical_depth = 0.0f;
    }

    renderer::CloudShadowFrame moved = prev;
    moved.look_at_m = prev.look_at_m + Vec3{500.0f, 0.0f, 0.0f};
    moved.light_position_m = prev.light_position_m + Vec3{0.0f, 50.0f, 0.0f};
    moved.light_direction = direction_at_angle(3.0f);

    const std::vector<u8> mask = renderer::cloud_shadow_half_res_new_data_mask(kResolution);
    renderer::CloudShadowTemporalValidity validity;
    validity.enabled = true;
    validity.new_data_mask = mask;
    const RunResult gated = run_blend(prev, moved, history, current, 0.5f, validity);
    CHECK(gated.stats.anchor_rebases == 1);
    for (u32 y = 0; y < kResolution; ++y) {
        for (u32 x = 0; x < kResolution; ++x) {
            const usize index = static_cast<usize>(y) * kResolution + x;
            if (mask[index] != 0) {
                CHECK_NEAR(gated.output[index].front_depth_km, current[index].front_depth_km,
                           1.0e-6);
                CHECK_NEAR(gated.output[index].mean_extinction,
                           history[index].mean_extinction * 0.5f, 1.0e-6);
            } else {
 // No new data: pure reprojected history, with the depth rebased into this volume.
                const f64 expected =
                    rebase_f64(history[index].front_depth_km, prev.light_position_m,
                               prev.light_direction, moved.light_position_m,
                               moved.light_direction);
                CHECK_NEAR(gated.output[index].front_depth_km, static_cast<f32>(expected), 1.0e-4);
                CHECK_NEAR(gated.output[index].mean_extinction, history[index].mean_extinction,
                           1.0e-6);
                CHECK_NEAR(gated.output[index].max_optical_depth,
                           history[index].max_optical_depth, 1.0e-6);
            }
        }
    }

 // An empty mask is the Whale full-res trace: every texel has new data, no pure-history texels.
    const RunResult full_res = run_blend(prev, moved, history, current, 0.5f,
                                         renderer::CloudShadowTemporalValidity{true});
    for (usize index = 0; index < history.size(); ++index) {
        CHECK_NEAR(full_res.output[index].front_depth_km, current[index].front_depth_km, 1.0e-6);
        CHECK_NEAR(full_res.output[index].mean_extinction, history[index].mean_extinction * 0.5f,
                   1.0e-6);
    }
}

TEST_CASE(cloud_shadow_temporal_default_off_byte_parity_and_guards) {
    const renderer::CloudShadowFrame frame = validity_frame();
    const std::vector<renderer::CloudShadowTexel> history = make_history();
    std::vector<renderer::CloudShadowTexel> current = history;
    for (renderer::CloudShadowTexel& texel : current) {
        texel.front_depth_km += 1.0f;
        texel.mean_extinction += 0.02f;
        texel.max_optical_depth += 0.2f;
    }

 // Default-off: the 4-arg v1 entry point and an explicitly disabled v2 struct are byte-identical.
    renderer::CloudShadowTemporalState state_v1;
    seed(state_v1, frame, history);
    const std::vector<renderer::CloudShadowTexel> v1 =
        renderer::blend_cloud_shadow_temporal(frame, current, state_v1, 0.5f);
    renderer::CloudShadowTemporalState state_disabled;
    seed(state_disabled, frame, history);
    const renderer::CloudShadowTemporalValidity disabled{};
    const std::vector<renderer::CloudShadowTexel> off =
        renderer::blend_cloud_shadow_temporal(frame, current, state_disabled, 0.5f, disabled);
    CHECK(same_map(v1, off));
    CHECK(same_map(state_v1.history, state_disabled.history));
    CHECK(state_v1.stats.rotation_cuts == 0);
    CHECK(state_disabled.stats.rotation_cuts == 0);
    CHECK(state_disabled.stats.anchor_rebases == 0);
    CHECK(state_disabled.stats.invalid_history_frames == 0);

 // Non-finite current light direction: a rotation cut, so the current trace is the answer.
    renderer::CloudShadowFrame nan_current = frame;
    nan_current.light_direction =
        Vec3{std::numeric_limits<f32>::quiet_NaN(), -1.0f, 0.0f};
    const RunResult nan_result = run_blend(frame, nan_current, history, current, 0.5f,
                                           renderer::CloudShadowTemporalValidity{true});
    CHECK(nan_result.stats.rotation_cuts == 1);
    CHECK(nan_result.stats.invalid_history_frames == 1);
    CHECK(same_map(nan_result.output, current));

 // Non-finite previous light direction in the history frame: also a cut.
    renderer::CloudShadowFrame nan_previous = frame;
    nan_previous.light_direction = Vec3{0.0f, -1.0f, std::numeric_limits<f32>::infinity()};
    const RunResult nan_prev_result = run_blend(nan_previous, frame, history, current, 0.5f,
                                                renderer::CloudShadowTemporalValidity{true});
    CHECK(nan_prev_result.stats.rotation_cuts == 1);
    CHECK(same_map(nan_prev_result.output, current));

 // Degenerate current light clip matrix => world_h.w == 0 => no history for any texel.
    renderer::CloudShadowFrame zero_w = frame;
    zero_w.light_clip_to_world = Mat4{};
    const RunResult zero_w_result = run_blend(frame, zero_w, history, current, 0.5f,
                                              renderer::CloudShadowTemporalValidity{true});
    CHECK(same_map(zero_w_result.output, current));

 // Degenerate previous light clip matrix => prev_clip.w == 0 => no history for any texel.
    renderer::CloudShadowFrame zero_prev_w = frame;
    zero_prev_w.world_to_light_clip = Mat4{};
    const RunResult zero_prev_result = run_blend(zero_prev_w, frame, history, current, 0.5f,
                                                 renderer::CloudShadowTemporalValidity{true});
    CHECK(same_map(zero_prev_result.output, current));

 // Every guarded output must be finite (a NaN leaking in would fail same_map anyway, but be
 // explicit about the contract).
    for (const renderer::CloudShadowTexel& texel : zero_w_result.output) {
        CHECK(std::isfinite(texel.front_depth_km));
        CHECK(std::isfinite(texel.mean_extinction));
        CHECK(std::isfinite(texel.max_optical_depth));
    }
}
