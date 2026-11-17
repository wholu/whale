#include "test_framework.h"
#include "unit/rhi/gpu_test_context.h"
#include "whale/renderer/FaceShading.h"
#include "whale/rhi/Device.h"
#include "whale/visage/FaceFrame.h"
#include "whale/visage/FaceLod.h"
#include "whale/visage/Morph.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::anim;

namespace {

MorphSet make_set(u32 target_count, u32 vertex_count = 4) {
    MorphSet set;
    set.vertex_count = vertex_count;
    for (u32 index = 0; index < target_count; ++index) {
        MorphTarget target;
        target.name = "target_" + std::to_string(index);
        target.name_hash = hash_name(target.name);
        target.vertex_offset = 0;
        target.deltas.assign(vertex_count, MorphDelta{});
        target.deltas[0].position = {0.010f * static_cast<f32>(index + 1), 0.0f, 0.0f};
        set.targets.push_back(std::move(target));
    }
    return set;
}

f32 smooth01(f32 value) {
    const f32 t = std::min(std::max(value, 0.0f), 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

} // namespace

TEST_CASE(visage_morph_weight_set_applies_sparse_override_and_additive) {
    MorphSet set = make_set(4);
    MorphWeightSet layer;
    layer.name = "test_preset";
    layer.keys = {{0u, 0.25f}, {2u, 0.80f}};
    REQUIRE(validate_morph_weight_set(layer, set.targets.size()));

    f32 weights[4] = {0.10f, 0.20f, 0.30f, 0.40f};
    MorphWeightSetStats stats;
    apply_morph_weight_set(layer, weights, MorphCombine::Override, &stats);
    CHECK_NEAR(weights[0], 0.25f, 1.0e-6f);
    CHECK_NEAR(weights[1], 0.20f, 1.0e-6f);
    CHECK_NEAR(weights[2], 0.80f, 1.0e-6f);
    CHECK_NEAR(weights[3], 0.40f, 1.0e-6f);
    CHECK(stats.applied_keys == 2u);

    apply_morph_weight_set(layer, weights, MorphCombine::Additive, &stats);
    CHECK_NEAR(weights[0], 0.50f, 1.0e-6f);
    CHECK_NEAR(weights[2], 1.00f, 1.0e-6f); // clamped once

    MorphWeightSet bad;
    bad.name = "bad";
    bad.keys = {{0u, 0.1f}, {0u, 0.2f}};
    std::string error;
    CHECK(!validate_morph_weight_set(bad, set.targets.size(), &error));
    CHECK(!error.empty());

    bad.keys = {{9u, 0.1f}};
    CHECK(!validate_morph_weight_set(bad, set.targets.size(), &error));

    f32 short_weights[2] = {0.0f, 0.0f};
    MorphWeightSetStats dropped;
    apply_morph_weight_set(layer, short_weights, MorphCombine::Additive, &dropped);
    CHECK(dropped.dropped_keys == 1u);
    CHECK_NEAR(short_weights[0], 0.25f, 1.0e-6f);
}

TEST_CASE(visage_morph_correctives_activate_from_combinations) {
    MorphSet set = make_set(3);
    MorphCorrectiveSet correctives;
    correctives.name = "test_correctives";
    const auto add = [&](const char* name, u32 output, u32 driver_a, u32 driver_b, MorphCorrectiveMode mode,
                         f32 threshold_a, f32 band_a, f32 threshold_b, f32 band_b, f32 scale) {
        MorphCorrective corrective;
        corrective.name = name;
        corrective.output_target = output;
        corrective.driver_a = driver_a;
        corrective.driver_b = driver_b;
        corrective.mode = mode;
        corrective.threshold_a = threshold_a;
        corrective.band_a = band_a;
        corrective.threshold_b = threshold_b;
        corrective.band_b = band_b;
        corrective.scale = scale;
        corrective.lod_mask = 0x01;
        correctives.correctives.push_back(std::move(corrective));
    };
    add("single", 2u, 0u, 0u, MorphCorrectiveMode::Single, 0.60f, 0.20f, 0.0f, 0.0f, 0.40f);
    add("pair", 2u, 0u, 1u, MorphCorrectiveMode::Pair, 0.40f, 0.20f, 0.40f, 0.20f, 0.25f);
    add("between", 1u, 0u, 0u, MorphCorrectiveMode::Between, 0.50f, 0.20f, 0.0f, 0.0f, 0.30f);
    REQUIRE(validate_morph_corrective_set(set, correctives));

    // Driver A is below the single threshold band -> only `between` contributes.
    const f32 below[3] = {0.10f, 0.0f, 0.0f};
    f32 out[3]{};
    MorphCorrectiveStats stats;
    evaluate_morph_correctives(set, correctives, below, out, 0, &stats);
    CHECK_NEAR(out[2], 0.0f, 1.0e-6f);
    CHECK_NEAR(out[1], 0.30f * 4.0f * 0.10f * 0.90f, 1.0e-5f);
    CHECK(stats.activated == 1u);

    // Both drivers active -> single + pair stack on target 2, clamped once.
    const f32 both[3] = {0.80f, 0.70f, 0.0f};
    evaluate_morph_correctives(set, correctives, both, out, 0, &stats);
    const f32 pair = 0.25f * smooth01((0.80f - 0.30f) / 0.20f) * smooth01((0.70f - 0.30f) / 0.20f);
    CHECK_NEAR(out[2], std::min(0.40f + pair, 1.0f), 1.0e-5f);
    CHECK(stats.activated == 3u);

    // Between peaks at 0.5 and returns to zero at both ends.
    const f32 middle[3] = {0.50f, 0.0f, 0.0f};
    evaluate_morph_correctives(set, correctives, middle, out, 0, &stats);
    CHECK_NEAR(out[1], 0.30f, 1.0e-5f);
    const f32 full[3] = {1.0f, 0.0f, 0.0f};
    evaluate_morph_correctives(set, correctives, full, out, 0, &stats);
    CHECK_NEAR(out[1], 0.0f, 1.0e-6f);

    // Determinism: the same inputs produce the same bytes.
    evaluate_morph_correctives(set, correctives, both, out, 0, nullptr);
    f32 again[3]{};
    evaluate_morph_correctives(set, correctives, both, again, 0, nullptr);
    CHECK_NEAR(again[0], out[0], 0.0f);
    CHECK_NEAR(again[1], out[1], 0.0f);
    CHECK_NEAR(again[2], out[2], 0.0f);

    // A non-finite driver is sanitized to zero rather than propagating NaN.
    const f32 bad[3] = {std::nanf(""), INFINITY, 0.0f};
    evaluate_morph_correctives(set, correctives, bad, out, 0, nullptr);
    for (f32 value : out) {
        CHECK(std::isfinite(value));
        CHECK(value >= 0.0f && value <= 1.0f);
    }

    // Correctives disabled at the LOD are skipped.
    correctives.correctives[0].lod_mask = 0x02;
    evaluate_morph_correctives(set, correctives, both, out, 0, &stats);
    CHECK(stats.lod_skipped >= 1u);
}

TEST_CASE(visage_morph_active_budget_ranks_by_weight_and_is_deterministic) {
    MorphSet set = make_set(5, 3);
    const f32 weights[5] = {0.10f, 0.90f, 0.25f, 0.70f, 0.05f};
    MorphActiveBudget budget;
    budget.max_active_targets = 3;
    budget.max_delta_ops = 1000;
    MorphActiveSet active;
    select_active_morphs(set, weights, 0, budget, active);
    REQUIRE(active.targets.size() == 3);
    // Largest weights first, then restored to ascending target order.
    CHECK(std::find(active.targets.begin(), active.targets.end(), 1u) != active.targets.end());
    CHECK(std::find(active.targets.begin(), active.targets.end(), 3u) != active.targets.end());
    CHECK(std::find(active.targets.begin(), active.targets.end(), 2u) != active.targets.end());
    CHECK(std::is_sorted(active.targets.begin(), active.targets.end()));
    CHECK(active.dropped_targets == 2u);
    CHECK(active.delta_ops == 3u * 3u * 3u);

    MorphActiveSet repeat;
    select_active_morphs(set, weights, 0, budget, repeat);
    REQUIRE(repeat.targets.size() == active.targets.size());
    for (usize index = 0; index < active.targets.size(); ++index) {
        CHECK(repeat.targets[index] == active.targets[index]);
        CHECK_NEAR(repeat.weights[index], active.weights[index], 0.0f);
    }

    // Delta-op budget can reduce the count even when the target count fits.
    budget.max_delta_ops = 10;
    select_active_morphs(set, weights, 0, budget, active);
    CHECK(active.targets.size() == 1u); // 3 vertices * 3 channels = 9 ops each
    CHECK(active.delta_ops <= 10u);

    std::vector<MorphVertex> vertices(3);
    MorphApplyStats stats;
    REQUIRE(apply_morphs_selected(set, active, vertices, true, &stats));
    CHECK(stats.applied_targets == 1u);
    CHECK_NEAR(vertices[0].position.x, 0.018f, 1.0e-6f); // target 1 weight 0.9, delta 0.02

    // A zero-weight target never enters the set.
    const f32 zero[5] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    select_active_morphs(set, zero, 0, budget, active);
    CHECK(active.empty());

    // Non-finite weights are dropped.
    const f32 nan_weights[5] = {std::nanf(""), INFINITY, 0.3f, 0.0f, 0.0f};
    select_active_morphs(set, nan_weights, 0, budget, active);
    CHECK(active.targets.size() == 1u);
    CHECK(active.targets[0] == 2u);
}

TEST_CASE(visage_face_lod_screen_error_hysteresis_and_morph_budget) {
    const FaceLodModel model = default_face_lod_model();
    FaceLodInput near_input;
    near_input.distance = 0.75f;
    near_input.bounds_radius = 0.175f;
    near_input.screen_height_px = 720.0f;
    near_input.active_morph_targets = 8;
    near_input.vertex_count = 4600;

    FaceLodState state;
    FaceLodDecision decision;
    select_face_lod(model, near_input, state, decision);
    CHECK(decision.lod == 0u);
    CHECK(decision.changed);
    CHECK_NEAR(decision.screen_error_px, 0.0f, 1.0e-6f);
    CHECK(decision.projected_radius_px > 100.0f);
    CHECK(decision.morph_cost_ops == 8ull * 4600ull * 3ull);

    // Far away: the coarsest level whose error stays inside the tolerance.
    FaceLodInput far_input = near_input;
    far_input.distance = 20.0f;
    select_face_lod(model, far_input, state, decision);
    CHECK(decision.lod == 3u);
    CHECK(decision.screen_error_px <= model.max_pop_px());
    CHECK(decision.hair_card_stride >= 1u);

    // Hysteresis band: the rule wants level 2, but level 3's error is still
    // inside tolerance*(1+hysteresis), so the state holds level 3.
    FaceLodInput margin_input = near_input;
    margin_input.distance = 7.0f;
    CHECK(face_lod_screen_error(model, margin_input, 3u) > model.tolerance_px);
    CHECK(face_lod_screen_error(model, margin_input, 3u) <= model.max_pop_px());
    select_face_lod(model, margin_input, state, decision);
    CHECK(state.lod == 3u);

    // Crossing the margin is the refine branch and lands on the desired level.
    margin_input.distance = 6.0f;
    CHECK(face_lod_screen_error(model, margin_input, 3u) > model.max_pop_px());
    select_face_lod(model, margin_input, state, decision);
    CHECK(state.lod == 2u);

    // Active targets above the coarse-level cap force a refinement instead of
    // silently dropping shapes.
    FaceLodInput heavy = near_input;
    heavy.distance = 20.0f;
    heavy.active_morph_targets = 40;
    FaceLodState heavy_state;
    select_face_lod(model, heavy, heavy_state, decision);
    CHECK(decision.lod == 0u);
    CHECK(!decision.budget_limited);

    // Above even the level-0 cap, level 0 is a hard cap: the drop is reported
    // instead of being applied silently.
    FaceLodInput over = near_input;
    over.active_morph_targets = 64;
    FaceLodState over_state;
    select_face_lod(model, over, over_state, decision);
    CHECK(decision.lod == 0u);
    CHECK(decision.budget_limited);
    CHECK(decision.dropped_targets == 16u);

    // NaN/zero inputs fall back without producing NaN.
    FaceLodInput bad_input;
    bad_input.distance = std::nanf("");
    bad_input.bounds_radius = -1.0f;
    bad_input.screen_height_px = std::nanf("");
    bad_input.vertical_fov_radians = 0.0f;
    bad_input.active_morph_targets = 0;
    bad_input.vertex_count = 0;
    FaceLodState bad_state;
    select_face_lod(model, bad_input, bad_state, decision);
    CHECK(std::isfinite(decision.screen_error_px));
    CHECK(std::isfinite(decision.projected_radius_px));
    CHECK(decision.lod < kFaceLodMaxLevels);
}

TEST_CASE(visage_skin_eye_teeth_lip_and_hair_bounds_hold_with_nan_inputs) {
    using namespace whale::renderer::face;
    for (f32 no_l = -1.0f; no_l <= 1.0f; no_l += 0.1f) {
        const SkinSample skin = skin_surface(no_l, 0.45f, 0.55f, 0.30f);
        CHECK(skin.energy >= 0.0f && skin.energy <= 1.0f);
        CHECK(skin.transmission >= 0.0f && skin.transmission <= 0.35f);
        CHECK(skin.scatter >= 0.0f && skin.scatter <= 0.5f);

        const TeethSample teeth = teeth_surface(no_l, 0.8f, 0.4f);
        CHECK(teeth.diffuse >= 0.0f && teeth.diffuse <= 1.0f);
        CHECK(teeth.translucency >= 0.0f && teeth.translucency <= 0.30f);
        CHECK(teeth.enamel >= 0.0f && teeth.enamel <= 1.0f);

        const LipSample lip = lip_surface(no_l, 0.35f, 0.8f);
        CHECK(lip.diffuse >= 0.0f && lip.diffuse <= 1.0f);
        CHECK(lip.scatter >= 0.0f && lip.scatter <= 0.5f);
        CHECK(lip.gloss >= 0.0f && lip.gloss <= 1.0f);

        const f32 anisotropies[3] = {-1.0f, 0.0f, 1.0f};
        for (f32 anisotropy : anisotropies) {
            const f32 spec =
                hair_anisotropic_specular({0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f},
                                          {0.2f, 0.4f, 0.8f}, 0.32f, 0.06f, anisotropy);
            CHECK(std::isfinite(spec));
            CHECK(spec >= 0.0f && spec <= 1.0f);
        }
        const f32 transmission = hair_strand_transmission(no_l, 0.8f, 0.85f);
        CHECK(transmission >= 0.0f && transmission <= 1.0f);
    }

    // Eye refraction is monotonic in IOR and bounded.
    const EyeSample low_ior =
        eye_shading({0.55f, 0.5f}, {0.5f, 0.0f}, {0.20f, 0.075f, 0.055f, 0.35f, 1.05f, 1.0f},
                    {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f});
    const EyeSample high_ior =
        eye_shading({0.55f, 0.5f}, {0.5f, 0.0f}, {0.20f, 0.075f, 0.055f, 0.35f, 1.80f, 1.0f},
                    {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f});
    CHECK(high_ior.pupil >= low_ior.pupil);
    CHECK(high_ior.cornea >= 0.0f && high_ior.cornea <= 1.0f);
    CHECK(low_ior.cornea >= 0.0f && low_ior.cornea <= 1.0f);

    const SkinSample bad_skin = skin_surface(std::nanf(""), std::nanf(""), INFINITY, -INFINITY);
    CHECK(std::isfinite(bad_skin.energy));
    const TeethSample bad_teeth = teeth_surface(INFINITY, std::nanf(""), std::nanf(""));
    CHECK(std::isfinite(bad_teeth.diffuse) && std::isfinite(bad_teeth.translucency));
    const LipSample bad_lip = lip_surface(std::nanf(""), INFINITY, std::nanf(""));
    CHECK(std::isfinite(bad_lip.diffuse) && std::isfinite(bad_lip.gloss));
    CHECK(std::isfinite(hair_anisotropic_specular({std::nanf(""), 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f},
                                                  {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 1.0f}, std::nanf(""),
                                                  INFINITY, std::nanf(""))));
}

TEST_CASE(visage_face_gpu_matches_cpu_reference) {
    whale_gpu_test::GpuContext gpu;
    if (!gpu.valid()) {
        gpu.skip("visage_face_gpu_matches_cpu_reference");
        return;
    }
    rhi::Device& device = gpu.device();
    if (!device.capabilities().compute) {
        test::count_gpu_skip();
        std::printf("    SKIP visage_face_gpu_matches_cpu_reference: no compute support\n");
        return;
    }

    struct Case {
        Vec3 normal;
        Vec3 view;
        Vec3 light;
        Vec3 tangent;
        Vec3 albedo;
        Vec2 uv;
        Vec2 gaze;
        f32 roughness;
        f32 thickness;
        f32 scatter;
        f32 anisotropy;
        f32 shift;
        Vec4 eye_params;
        Vec4 face_params;
        Vec4 face_params2;
        Vec4 hair_params;
    };
    std::vector<Case> cases;
    cases.push_back({{0.0f, 0.0f, 1.0f},
                     {0.0f, 0.0f, 1.0f},
                     {0.2f, 0.3f, 0.8f},
                     {0.0f, 1.0f, 0.0f},
                     {0.82f, 0.64f, 0.55f},
                     {0.5f, 0.5f},
                     {0.0f, 0.0f},
                     0.45f,
                     0.55f,
                     0.30f,
                     0.30f,
                     0.06f,
                     {0.20f, 0.075f, 0.055f, 0.35f},
                     {1.376f, 0.28f, 0.35f, 0.30f},
                     {0.55f, 1.0f, 0.0f, 0.0f},
                     {0.06f, 0.12f, 0.85f, 0.0f}});
    cases.push_back({{0.3f, 0.5f, 0.8f},
                     {0.6f, 0.8f, 0.0f},
                     {-0.4f, 0.2f, 0.9f},
                     {0.0f, 1.0f, 0.0f},
                     {0.68f, 0.30f, 0.31f},
                     {0.55f, 0.5f},
                     {0.3f, -0.2f},
                     0.30f,
                     0.25f,
                     0.45f,
                     -0.60f,
                     0.10f,
                     {0.18f, 0.070f, 0.050f, 0.60f},
                     {1.520f, 0.40f, 0.42f, 0.10f},
                     {0.25f, 0.75f, 0.0f, 0.0f},
                     {0.10f, 0.40f, 0.70f, 0.0f}});
    cases.push_back({{-0.4f, -0.2f, 0.9f},
                     {0.3f, 0.4f, 0.8f},
                     {0.1f, 0.9f, 0.4f},
                     {0.2f, 0.9f, 0.1f},
                     {0.93f, 0.90f, 0.82f},
                     {0.5f, 0.5f},
                     {-0.4f, 0.3f},
                     0.18f,
                     0.90f,
                     0.10f,
                     0.90f,
                     -0.05f,
                     {0.24f, 0.090f, 0.060f, 0.20f},
                     {1.700f, 0.12f, 0.20f, 0.70f},
                     {0.90f, 0.35f, 0.0f, 0.0f},
                     {-0.05f, 0.90f, 0.95f, 0.0f}});
    cases.push_back({{0.0f, 1.0f, 0.0f},
                     {0.0f, 0.0f, 1.0f},
                     {0.0f, -0.6f, -0.8f},
                     {1.0f, 0.0f, 0.0f},
                     {0.17f, 0.10f, 0.24f},
                     {0.1f, 0.9f},
                     {0.0f, 0.0f},
                     0.65f,
                     0.70f,
                     0.55f,
                     -0.20f,
                     0.20f,
                     {0.20f, 0.075f, 0.055f, 0.0f},
                     {1.376f, 0.28f, 0.35f, -0.35f},
                     {0.70f, 1.0f, 0.0f, 0.0f},
                     {0.20f, 0.12f, 0.40f, 0.0f}});
    cases.push_back({{0.2f, 0.1f, 0.97f},
                     {0.1f, 0.2f, 0.97f},
                     {0.7f, 0.7f, 0.1f},
                     {0.1f, 0.99f, 0.0f},
                     {0.74f, 0.27f, 0.31f},
                     {0.5f, 0.5f},
                     {1.0f, 1.0f},
                     0.95f,
                     0.10f,
                     0.05f,
                     0.0f,
                     0.0f,
                     {0.20f, 0.075f, 0.055f, 1.0f},
                     {1.050f, 0.30f, 0.38f, 0.0f},
                     {0.10f, 1.0f, 0.0f, 0.0f},
                     {0.0f, 0.0f, 1.0f, 0.0f}});
    cases.push_back({{0.0f, -1.0f, 0.0f},
                     {0.0f, 0.0f, 1.0f},
                     {0.0f, 0.0f, 1.0f},
                     {1.0f, 0.0f, 0.0f},
                     {0.70f, 0.70f, 0.70f},
                     {0.5f, 0.5f},
                     {0.0f, 0.0f},
                     0.05f,
                     0.0f,
                     0.0f,
                     0.0f,
                     0.0f,
                     {0.20f, 0.075f, 0.055f, 0.0f},
                     {2.000f, 1.0f, 1.0f, 1.0f},
                     {0.0f, 1.0f, 0.0f, 0.0f},
                     {0.0f, 0.0f, 1.0f, 0.0f}});
    // Low-quality eye: refraction = 0 removes the corneal Fresnel term and the
    // parallax offset while the sclera/iris/limbal/pupil masks stay.
    const usize low_eye_index = cases.size();
    cases.push_back({{0.0f, 0.0f, 1.0f},
                     {0.0f, 0.0f, 1.0f},
                     {0.2f, 0.3f, 0.8f},
                     {0.0f, 1.0f, 0.0f},
                     {0.82f, 0.64f, 0.55f},
                     {0.55f, 0.5f},
                     {0.5f, 0.1f},
                     0.45f,
                     0.55f,
                     0.30f,
                     0.0f,
                     0.06f,
                     {0.20f, 0.075f, 0.055f, 0.0f},
                     {1.376f, 0.28f, 0.35f, 0.30f},
                     {0.55f, 0.0f, 0.0f, 0.0f},
                     {0.06f, 0.12f, 0.85f, 0.0f}});
    // Low-quality hair: secondary = 0 removes the wider shifted lobe only.
    const usize low_hair_index = cases.size();
    cases.push_back({{0.0f, 0.0f, 1.0f},
                     {0.0f, 0.0f, 1.0f},
                     {0.0f, 0.0f, 1.0f},
                     {0.0f, 1.0f, 0.0f},
                     {0.30f, 0.20f, 0.10f},
                     {0.5f, 0.5f},
                     {0.0f, 0.0f},
                     0.55f,
                     0.40f,
                     0.30f,
                     -0.35f,
                     0.06f,
                     {0.20f, 0.075f, 0.055f, 0.0f},
                     {1.376f, 0.28f, 0.35f, -0.35f},
                     {0.40f, 1.0f, 0.0f, 0.0f},
                     {0.06f, 0.0f, 0.85f, 0.0f}});
    // Same hair geometry with the full secondary lobe, to prove the switch is live.
    const usize full_hair_index = cases.size();
    cases.push_back({{0.0f, 0.0f, 1.0f},
                     {0.0f, 0.0f, 1.0f},
                     {0.0f, 0.0f, 1.0f},
                     {0.0f, 1.0f, 0.0f},
                     {0.30f, 0.20f, 0.10f},
                     {0.5f, 0.5f},
                     {0.0f, 0.0f},
                     0.55f,
                     0.40f,
                     0.30f,
                     -0.35f,
                     0.06f,
                     {0.20f, 0.075f, 0.055f, 0.0f},
                     {1.376f, 0.28f, 0.35f, -0.35f},
                     {0.40f, 1.0f, 0.0f, 0.0f},
                     {0.06f, 1.0f, 0.85f, 0.0f}});
    // Degenerate directions: T parallel to N (cross(N,T) == 0) and V + L == 0. The GPU guards
    // added to face.glsl must keep every composed output finite instead of face.frag's magenta
    // replacement. The CPU mirror's unguarded cross(N,T) is NaN, so this case only checks the GPU.
    const usize degenerate_index = cases.size();
    cases.push_back({{0.0f, 1.0f, 0.0f},
                     {0.0f, -1.0f, 0.0f},
                     {0.0f, 1.0f, 0.0f},
                     {0.0f, -1.0f, 0.0f},
                     {0.40f, 0.40f, 0.40f},
                     {0.5f, 0.5f},
                     {0.0f, 0.0f},
                     0.30f,
                     0.50f,
                     0.50f,
                     0.0f,
                     1.0f,
                     {0.20f, 0.075f, 0.055f, 0.5f},
                     {1.376f, 0.28f, 0.35f, 0.30f},
                     {0.5f, 1.0f, 0.0f, 0.0f},
                     {0.06f, 0.8f, 0.85f, 0.0f}});

    const usize case_count = cases.size();
    std::vector<Vec4> input;
    input.reserve(case_count * 10u);
    for (const Case& item : cases) {
        input.push_back(Vec4{item.normal, item.roughness});
        input.push_back(Vec4{item.view, item.thickness});
        input.push_back(Vec4{item.light, item.scatter});
        input.push_back(Vec4{item.tangent, item.anisotropy});
        input.push_back(Vec4{item.albedo, item.shift});
        input.push_back(Vec4{item.uv.x, item.uv.y, item.gaze.x, item.gaze.y});
        input.push_back(item.eye_params);
        input.push_back(item.face_params);
        input.push_back(item.face_params2);
        input.push_back(item.hair_params);
    }
    const usize input_bytes = input.size() * sizeof(Vec4);
    const usize output_bytes = case_count * 13u * sizeof(Vec4);

    const std::vector<rhi::DescriptorBinding> bindings = {
        {0, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
        {1, rhi::DescriptorType::StorageBuffer, rhi::ShaderStage::Compute},
    };
    auto layout = device.create_descriptor_set_layout(bindings);
    REQUIRE(layout != nullptr);
    auto gpu_input = device.create_buffer(input.data(), input_bytes, rhi::BufferUsage::Storage);
    auto gpu_output = device.create_buffer(nullptr, output_bytes, rhi::BufferUsage::Storage);
    auto staging = device.create_buffer(nullptr, output_bytes, rhi::BufferUsage::Staging);
    REQUIRE(gpu_input != nullptr);
    REQUIRE(gpu_output != nullptr);
    REQUIRE(staging != nullptr);
    auto descriptors = device.create_descriptor_set(*layout);
    REQUIRE(descriptors != nullptr);
    descriptors->write_storage_buffer(0, *gpu_input, input_bytes);
    descriptors->write_storage_buffer(1, *gpu_output, output_bytes);

    const std::vector<u8> spirv = whale_gpu_test::read_test_spirv("visage_face_probe.comp.spv");
    REQUIRE(!spirv.empty());
    const rhi::DescriptorSetLayout* layouts[] = {layout.get()};
    rhi::ComputePipelineDesc pipeline_desc;
    pipeline_desc.spirv = spirv;
    pipeline_desc.descriptor_layouts = layouts;
    pipeline_desc.push_constant_size = sizeof(u32);
    pipeline_desc.name = "visage-face-parity";
    auto pipeline = device.create_compute_pipeline(pipeline_desc);
    REQUIRE(pipeline != nullptr);

    const u32 count = static_cast<u32>(case_count);
    REQUIRE(device.submit_immediate([&](rhi::CommandList& commands) {
        commands.bind_compute_pipeline(*pipeline);
        commands.bind_compute_descriptor_set(0, *descriptors);
        commands.push_compute_constants(&count, sizeof(count));
        commands.dispatch((count + 63u) / 64u);
        commands.buffer_barrier(*gpu_output, rhi::BufferAccess::ShaderWrite, rhi::BufferAccess::TransferRead);
        commands.copy_buffer(*gpu_output, *staging, output_bytes);
    }));

    std::vector<Vec4> results(case_count * 13u);
    REQUIRE(staging->read(results.data(), output_bytes));

    const Vec3 light_color{1.0f, 1.0f, 1.0f};
    f32 max_error = 0.0f;
    for (usize index = 0; index < case_count; ++index) {
        if (index == degenerate_index) {
            // The CPU mirror's unguarded cross(N,T) is NaN; the GPU guard check is separate.
            continue;
        }
        const Case& item = cases[index];
        const renderer::face::FaceMaterialParams params =
            renderer::face::FaceMaterialParams::from_lobes(item.face_params, item.face_params2);
        const renderer::face::HairParams hair = renderer::face::HairParams::from_lobes(item.hair_params);
        const f32 no_l = dot(item.normal, item.light);
        const f32 no_v = dot(item.normal, item.view);

        const renderer::face::SkinSample skin =
            renderer::face::skin_surface(no_l, 0.45f, item.thickness, item.scatter);
        renderer::face::EyeParams eye_params;
        eye_params.iris_radius = item.eye_params.x;
        eye_params.pupil_radius = item.eye_params.y;
        eye_params.limbal_width = item.eye_params.z;
        eye_params.parallax = item.eye_params.w;
        eye_params.cornea_ior = params.cornea_ior;
        eye_params.refraction = params.eye_refraction;
        const renderer::face::EyeSample eye =
            renderer::face::eye_shading(item.uv, item.gaze, eye_params, item.light, item.view);
        const f32 coating = item.roughness < 0.25f ? 1.0f : 0.6f;
        const renderer::face::TeethSample teeth =
            renderer::face::teeth_surface(no_l, coating, params.teeth_translucency);
        const renderer::face::LipSample lip =
            renderer::face::lip_surface(no_l, params.lip_scatter, 1.0f - item.roughness);
        const renderer::face::HairLobes lobes = renderer::face::hair_strand_lobes(
            item.tangent, item.normal, item.view, item.light, item.roughness, item.shift, item.anisotropy);
        const f32 hair_spec = renderer::face::hair_anisotropic_specular(
            item.tangent, item.normal, item.view, item.light, item.roughness, item.shift, item.anisotropy);
        const f32 hair_transmission = renderer::face::hair_strand_transmission(no_l, no_v, 0.85f);
        const f32 hair_shadow = renderer::face::hair_shadow_opacity(1.0f, hair.opacity);

        const Vec3 bitangent = normalize(cross(item.normal, item.tangent));
        const Vec3 skin_light = renderer::face::skin_lighting(item.normal, item.view, item.light, item.albedo,
                                                              light_color, item.roughness, 1.0f, params);
        const Vec3 eye_light =
            renderer::face::eye_lighting(item.normal, item.tangent, bitangent, item.view, item.light, item.uv,
                                         item.gaze, eye_params, item.albedo, light_color);
        const Vec3 teeth_light = renderer::face::teeth_lighting(
            item.normal, item.view, item.light, item.albedo, light_color, item.roughness, params);
        const Vec3 lip_light = renderer::face::lip_lighting(item.normal, item.view, item.light, item.albedo,
                                                            light_color, item.roughness, params);
        const Vec3 hair_light =
            renderer::face::hair_lighting(item.normal, item.tangent, item.view, item.light, item.albedo,
                                          light_color, item.roughness, hair, params);

        const usize base = index * 13u;
        const f32 expected[44] = {skin.wrap,
                                  skin.scatter,
                                  skin.transmission,
                                  skin.energy,
                                  eye.sclera,
                                  eye.iris,
                                  eye.limbal,
                                  eye.pupil,
                                  eye.catchlight,
                                  eye.cornea,
                                  0.0f,
                                  0.0f,
                                  teeth.diffuse,
                                  teeth.translucency,
                                  teeth.enamel,
                                  0.0f,
                                  lip.diffuse,
                                  lip.scatter,
                                  lip.gloss,
                                  0.0f,
                                  hair_spec,
                                  lobes.secondary,
                                  hair_transmission,
                                  hair_shadow,
                                  skin_light.x,
                                  skin_light.y,
                                  skin_light.z,
                                  0.0f,
                                  eye_light.x,
                                  eye_light.y,
                                  eye_light.z,
                                  0.0f,
                                  teeth_light.x,
                                  teeth_light.y,
                                  teeth_light.z,
                                  0.0f,
                                  lip_light.x,
                                  lip_light.y,
                                  lip_light.z,
                                  0.0f,
                                  hair_light.x,
                                  hair_light.y,
                                  hair_light.z,
                                  0.0f};
        for (usize component = 0; component < 11u; ++component) {
            const Vec4& actual = results[base + component];
            const f32 actual_values[4] = {actual.x, actual.y, actual.z, actual.w};
            for (usize lane = 0; lane < 4u; ++lane) {
                max_error =
                    std::max(max_error, std::fabs(actual_values[lane] - expected[component * 4u + lane]));
            }
        }

        // face.frag final guard, probed on the GPU: a non-finite colour becomes magenta,
        // a finite colour passes through unchanged.
        const Vec4& guarded = results[base + 11u];
        CHECK_NEAR(guarded.x, 1.0, 1.0e-6);
        CHECK_NEAR(guarded.y, 0.0, 1.0e-6);
        CHECK_NEAR(guarded.z, 1.0, 1.0e-6);
        const Vec4& finite_guard = results[base + 12u];
        CHECK_NEAR(finite_guard.x, 0.25, 1.0e-6);
        CHECK_NEAR(finite_guard.y, 0.50, 1.0e-6);
        CHECK_NEAR(finite_guard.z, 0.75, 1.0e-6);
    }
    const usize degenerate_base = degenerate_index * 13u;
    for (usize component = 0; component < 11u; ++component) {
        const Vec4& value = results[degenerate_base + component];
        CHECK(std::isfinite(value.x));
        CHECK(std::isfinite(value.y));
        CHECK(std::isfinite(value.z));
        CHECK(std::isfinite(value.w));
    }
    std::printf("    parity face: max abs error %.8f\n", static_cast<double>(max_error));
    CHECK(max_error <= 2.0e-4f);

    // GPU assertions for the low-quality contracts, independent of the CPU mirror.
    const usize low_eye_base = low_eye_index * 13u;
    CHECK(results[low_eye_base + 2u].y <= 1.0e-6f); // refraction = 0 -> no cornea
    CHECK(results[low_eye_base + 1u].y > 0.0f);     // iris mask survives
    const usize low_hair_base = low_hair_index * 13u;
    const usize full_hair_base = full_hair_index * 13u;
    CHECK(results[low_hair_base + 10u].x != results[full_hair_base + 10u].x);
    CHECK(results[low_hair_base + 10u].x <= results[full_hair_base + 10u].x);
}

TEST_CASE(visage_correctives_follow_the_selected_lod_without_a_frame_lag) {
    MorphSet set = make_set(6, 4);
    for (MorphTarget& target : set.targets) {
        target.lod_mask = 0x0F;
    }
    MorphCorrective corrective;
    corrective.name = "selected_lod_probe";
    corrective.output_target = 5u;
    corrective.driver_a = 0u;
    corrective.mode = MorphCorrectiveMode::Single;
    corrective.threshold_a = 0.5f;
    corrective.band_a = 0.2f;
    corrective.scale = 0.5f;
    corrective.lod_mask = 0x01; // level 0 only
    MorphCorrectiveSet correctives;
    correctives.name = "selected_lod";
    correctives.correctives.push_back(corrective);

    const f32 base[6] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    f32 corrected[6]{};
    FaceLodInput near_input;
    near_input.distance = 0.75f;
    near_input.bounds_radius = 0.175f;
    near_input.screen_height_px = 720.0f;
    near_input.vertex_count = 4;
    FaceLodState state;
    state.lod = 3;
    state.initialized = true;
    FaceLodDecision decision;
    MorphActiveSet active;
    FaceMorphFrameStats stats;
    MorphActiveBudget budget;
    solve_face_morph_frame(default_face_lod_model(), set, correctives, base, corrected, near_input, budget,
                           state, decision, active, &stats);

    // The corrective is level-0 only. The previous frame was level 3; the old
    // order evaluated the correctives with level 3 and never re-ran them at the
    // selected level. The solved frame must apply it at level 0 in the same frame.
    CHECK(decision.lod == 0u);
    CHECK(stats.evaluated_lod == decision.lod);
    CHECK(stats.lod_settled);
    CHECK(stats.lod_iterations >= 2u);
    CHECK(corrected[5] > 0.0f);

    // Mirror case: the corrective is level-3 only and the previous frame was
    // level 0. Selection coarsens to level 3, then the corrective runs there.
    corrective.lod_mask = 0x08;
    correctives.correctives[0] = corrective;
    f32 reversed[6]{};
    FaceLodState coarse_state;
    coarse_state.lod = 0;
    coarse_state.initialized = true;
    FaceLodInput far_input = near_input;
    far_input.distance = 20.0f;
    solve_face_morph_frame(default_face_lod_model(), set, correctives, base, reversed, far_input, budget,
                           coarse_state, decision, active, &stats);
    CHECK(decision.lod == 3u);
    CHECK(stats.evaluated_lod == decision.lod);
    CHECK(stats.lod_settled);
    CHECK(reversed[5] > 0.0f);
}

TEST_CASE(visage_lod_counts_only_targets_active_at_the_candidate_level) {
    MorphSet set = make_set(40, 4);
    for (MorphTarget& target : set.targets) {
        // Every target is only valid at level 1. At level 0 and level 3 they contribute no work,
        // so their weights must not consume the level-0 (or level-3) morph budget.
        target.lod_mask = 0x02;
    }
    MorphCorrectiveSet correctives;
    std::array<f32, 40> base{};
    base.fill(0.5f);
    std::array<f32, 40> corrected{};
    FaceLodInput far_input;
    far_input.distance = 20.0f;
    far_input.bounds_radius = 0.175f;
    far_input.screen_height_px = 720.0f;
    far_input.vertex_count = 4;
    FaceLodState state;
    state.lod = 0;
    state.initialized = true;
    FaceLodDecision decision;
    MorphActiveSet active;
    FaceMorphFrameStats stats;
    MorphActiveBudget budget;
    solve_face_morph_frame(default_face_lod_model(), set, correctives, base, corrected, far_input, budget,
                           state, decision, active, &stats);

    // The old count treated all 40 non-zero weights as active at every level. At level 3 that
    // exceeded the level-3 budget and forced the selector back to level 0, where the targets are
    // masked out anyway. Counting per candidate level lets the geometry error coarsen to 3.
    CHECK(decision.lod == 3u);
    CHECK(stats.evaluated_lod == decision.lod);
    CHECK(active.targets.empty());
    CHECK(active.dropped_targets == 0u);
}

TEST_CASE(visage_face_frame_reports_targets_dropped_above_the_level0_cap) {
    MorphSet set = make_set(64, 4);
    for (MorphTarget& target : set.targets) {
        target.lod_mask = 0x0F;
    }
    std::vector<f32> base(64, 0.5f);
    std::vector<f32> corrected(64, 0.0f);
    MorphCorrectiveSet correctives;
    correctives.name = "none";

    FaceLodInput input;
    input.distance = 0.75f;
    input.bounds_radius = 0.175f;
    input.screen_height_px = 720.0f;
    input.vertex_count = 4;
    FaceLodState state;
    FaceLodDecision decision;
    MorphActiveSet active;
    FaceMorphFrameStats stats;
    MorphActiveBudget budget;
    solve_face_morph_frame(default_face_lod_model(), set, correctives, base, corrected, input, budget, state,
                           decision, active, &stats);

    CHECK(decision.lod == 0u);
    CHECK(decision.budget_limited);
    CHECK(decision.dropped_targets == 16u);
    CHECK(stats.dropped_targets == 16u);
    CHECK(stats.active_targets == 48u);
    CHECK(active.targets.size() == 48u);
    CHECK(active.targets.back() == 47u); // ties rank by ascending target index
}

TEST_CASE(visage_low_quality_eye_and_hair_contracts_hold) {
    using namespace whale::renderer::face;
    EyeParams eye;
    eye.iris_radius = 0.20f;
    eye.pupil_radius = 0.075f;
    eye.limbal_width = 0.055f;
    eye.parallax = 0.0f;
    eye.cornea_ior = 1.376f;
    eye.refraction = 1.0f;
    const Vec3 light{0.7f, 0.2f, 0.7f};
    const Vec3 view{0.6f, 0.3f, 0.7f};
    const EyeSample full = eye_shading({0.55f, 0.5f}, {0.4f, 0.1f}, eye, light, view);
    EyeParams low_eye = eye;
    low_eye.refraction = 0.0f;
    const EyeSample low = eye_shading({0.55f, 0.5f}, {0.4f, 0.1f}, low_eye, light, view);
    CHECK(full.cornea > 0.0f);
    CHECK_NEAR(low.cornea, 0.0f, 0.0f);
    CHECK_NEAR(low.iris, full.iris, 1.0e-6f); // masks keep working

    FaceMaterialParams params;
    params.hair_anisotropy = -0.35f;
    const Vec3 normal{0.0f, 0.0f, 1.0f};
    const Vec3 tangent{0.0f, 1.0f, 0.0f};
    const Vec3 hair_view{0.0f, 0.0f, 1.0f};
    const Vec3 hair_light{0.0f, 0.0f, 1.0f};
    const Vec3 albedo{0.30f, 0.20f, 0.10f};
    HairParams hair;
    hair.shift = 0.06f;
    hair.secondary = 0.0f;
    const HairLobes lobes =
        hair_strand_lobes(tangent, normal, hair_view, hair_light, 0.55f, hair.shift, params.hair_anisotropy);
    CHECK(lobes.primary > 0.0f);
    CHECK(lobes.secondary > 0.0f);

    const f32 primary_gain = 0.60f * (1.0f - 0.25f * params.hair_anisotropy);
    const Vec3 expected_highlight =
        mix3(Vec3{1.0f, 1.0f, 1.0f}, albedo, 0.35f) * (lobes.primary * primary_gain * 0.65f);
    const Vec3 low_hair = hair_lighting(normal, tangent, hair_view, hair_light, albedo,
                                        Vec3{1.0f, 1.0f, 1.0f}, 0.55f, hair, params);
    // Light and view along the normal: wrapped diffuse is 1 and the backlit term
    // is zero, so the result is the albedo plus the primary lobe only.
    CHECK_NEAR(low_hair.x, albedo.x + expected_highlight.x, 1.0e-5f);
    CHECK_NEAR(low_hair.y, albedo.y + expected_highlight.y, 1.0e-5f);
    CHECK_NEAR(low_hair.z, albedo.z + expected_highlight.z, 1.0e-5f);

    HairParams full_hair = hair;
    full_hair.secondary = 1.0f;
    const Vec3 bright = hair_lighting(normal, tangent, hair_view, hair_light, albedo, Vec3{1.0f, 1.0f, 1.0f},
                                      0.55f, full_hair, params);
    CHECK(bright.x > low_hair.x); // secondary = 0 did not dim the primary lobe
    CHECK(bright.y > low_hair.y);
    CHECK(bright.z > low_hair.z);
}

TEST_CASE(visage_composed_face_lighting_guards_non_finite_inputs) {
    using namespace whale::renderer::face;
    FaceMaterialParams params;
    params.hair_anisotropy = std::nanf("");
    HairParams hair;
    hair.shift = INFINITY;
    hair.secondary = std::nanf("");
    const Vec3 bad{std::nanf(""), INFINITY, -INFINITY};
    const Vec3 light_color{1.0f, 1.0f, 1.0f};
    const auto finite3 = [](Vec3 value) {
        return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
    };
    CHECK(finite3(skin_lighting(bad, bad, bad, bad, bad, std::nanf(""), INFINITY, params)));
    CHECK(finite3(eye_lighting(bad, bad, bad, bad, bad, {std::nanf(""), INFINITY}, {std::nanf(""), INFINITY},
                               EyeParams{}, bad, bad)));
    CHECK(finite3(teeth_lighting(bad, bad, bad, bad, light_color, std::nanf(""), params)));
    CHECK(finite3(lip_lighting(bad, bad, bad, bad, light_color, std::nanf(""), params)));
    CHECK(finite3(hair_lighting(bad, bad, bad, bad, bad, light_color, std::nanf(""), hair, params)));
}

TEST_CASE(visage_morph_corrective_aliased_output_matches_out_of_place) {
    MorphSet set = make_set(3);
    MorphCorrectiveSet correctives;
    correctives.name = "alias";

    // The first corrective writes target 1 from driver 0; the second reads target 1
    // as its driver. The documented alias contract says correctives only see the
    // sanitized base array, so the second must not fire from the first output.
    MorphCorrective first;
    first.name = "first";
    first.output_target = 1u;
    first.driver_a = 0u;
    first.mode = MorphCorrectiveMode::Single;
    first.threshold_a = 0.5f;
    first.band_a = 0.2f;
    first.scale = 0.5f;
    first.lod_mask = 0x01;
    correctives.correctives.push_back(first);

    MorphCorrective second = first;
    second.name = "second";
    second.output_target = 2u;
    second.driver_a = 1u;
    correctives.correctives.push_back(second);
    REQUIRE(validate_morph_corrective_set(set, correctives));

    const f32 base[3] = {0.9f, 0.0f, 0.0f};
    f32 out_of_place[3]{};
    f32 aliased[3] = {0.9f, 0.0f, 0.0f};
    evaluate_morph_correctives(set, correctives, base, out_of_place, 0, nullptr);
    evaluate_morph_correctives(set, correctives, aliased, aliased, 0, nullptr);

    CHECK(out_of_place[1] > 0.0f);
    CHECK_NEAR(out_of_place[2], 0.0f, 1.0e-6f);
    for (usize index = 0; index < 3u; ++index) {
        CHECK_NEAR(aliased[index], out_of_place[index], 0.0f);
    }
}
