#include "cluster/ClusterGrid.h"
#include "lux/Lux.h"
#include "lux/LuxClusterPlan.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace whale;
using namespace whale::renderer::lux;

namespace {

Mat4 test_projection() {
    return Mat4::perspective_rh_zo(1.0471976f, 16.0f / 9.0f, 0.1f, 1000.0f);
}

// Deterministic scene: `count` point lights in a 20 x 6 x 20 m box around the origin, varying
// colour and intensity. Positions are world space; the cluster test converts to view space.
std::vector<Light> make_lights(u32 count, u32 seed) {
    std::vector<Light> lights;
    lights.reserve(count);
    u32 state = seed;
    const auto next = [&state]() {
        state = state * 1664525u + 1013904223u;
        return static_cast<f32>(state >> 8) / 16777216.0f;
    };
    for (u32 index = 0; index < count; ++index) {
        Light light;
        light.position = {next() * 20.0f - 10.0f, 0.3f + next() * 5.7f, next() * 20.0f - 10.0f};
        light.color = {0.5f + next() * 0.5f, 0.3f + next() * 0.7f, 0.2f + next() * 0.8f};
        light.intensity = 4.0f + next() * 24.0f;
        light.range = 1.5f + next() * 5.0f;
        light.type = (index % 9u) == 0u ? static_cast<u32>(LightType::Spot)
                                        : static_cast<u32>(LightType::Point);
        if (light.type == static_cast<u32>(LightType::Spot)) {
            light.direction = normalize(Vec3{next() - 0.5f, -1.0f, next() - 0.5f});
            light.inner_cos = std::cos(0.20f);
            light.outer_cos = std::cos(0.55f);
        }
        light.shadow_mask = (index % 4u) == 0u ? 1u : 0u;
        lights.push_back(light);
    }
    return lights;
}

std::vector<renderer::cluster::ClusterLight> to_view_lights(const std::vector<Light>& lights, const Mat4& view) {
    std::vector<renderer::cluster::ClusterLight> view_lights;
    view_lights.reserve(lights.size());
    for (const Light& light : lights) {
        const Vec4 world = view * Vec4(light.position, 1.0f);
        const Vec3 view_position{world.x, world.y, world.z};
        if (light.type == static_cast<u32>(LightType::Spot)) {
            const Vec4 direction = view * Vec4(light.direction, 0.0f);
            view_lights.push_back(renderer::cluster::make_spot_light(
                view_position, Vec3{direction.x, direction.y, direction.z}, light.range,
                std::acos(std::clamp(light.inner_cos, -1.0f, 1.0f)),
                std::acos(std::clamp(light.outer_cos, -1.0f, 1.0f)), light.color, light.intensity, 0u,
                light.ies_profile));
        } else {
            view_lights.push_back(renderer::cluster::make_point_light(
                view_position, light.range, light.color, light.intensity, 0u, light.ies_profile));
        }
    }
    return view_lights;
}

Surface make_surface() {
    Surface surface;
    surface.position = {0.4f, 1.3f, -2.0f};
    surface.normal = normalize(Vec3{0.1f, 1.0f, 0.2f});
    surface.view = normalize(Vec3{-0.2f, 0.4f, 1.0f});
    surface.albedo = {0.55f, 0.45f, 0.35f};
    surface.metallic = 0.15f;
    surface.roughness = 0.35f;
    return surface;
}

std::vector<u64> light_keys(const std::vector<Light>& lights) {
    std::vector<u64> keys;
    keys.reserve(lights.size());
    for (const Light& light : lights) {
        keys.push_back(light_key(light));
    }
    return keys;
}

renderer::lux::ClusterPlanConfig plan_config(u64 bytes, u32 per_cluster) {
    renderer::lux::ClusterPlanConfig config;
    config.index_budget_bytes = bytes;
    config.max_lights_per_cluster = per_cluster;
    return config;
}

} // namespace

TEST_CASE(lux_layout_contract) {
    CHECK(sizeof(FrameParams) == 288u);
    CHECK(kDefaultBudget == 16u);
    CHECK(kMaxBudget >= kDefaultBudget);
    CHECK(kHistorySlots == 2u);
    CHECK(sizeof(renderer::cluster::ClusterLight) == 64u);
}

TEST_CASE(lux_budget_clamp) {
    CHECK(clamp_budget(0).lights_per_pixel == 1u);
    CHECK(clamp_budget(1).lights_per_pixel == 1u);
    CHECK(clamp_budget(7).lights_per_pixel == 7u);
    CHECK(clamp_budget(16).lights_per_pixel == 16u);
    CHECK(clamp_budget(1000).lights_per_pixel == kMaxBudget);
    CHECK(clamp_budget(16).valid());

    const Budget budget = clamp_budget(8);
    CHECK(sample_count_for(0, budget) == 0u);
    CHECK(sample_count_for(3, budget) == 3u);
    CHECK(sample_count_for(8, budget) == 8u);
    CHECK(sample_count_for(64, budget) == 8u);
}

TEST_CASE(lux_capability_fallback) {
    Capabilities none;
    CHECK(!none.usable());

    Capabilities missing_cluster;
    missing_cluster.compute = true;
    CHECK(!missing_cluster.usable());

    Capabilities full;
    full.compute = true;
    full.cluster_module = true;
    full.temporal_history = true;
    CHECK(full.usable());

    CHECK(select_shadow_path(full, false) == ShadowPath::None);
    CHECK(select_shadow_path(full, true) == ShadowPath::CascadedSun);
    Capabilities paged = full;
    paged.paged_atlas = true;
    CHECK(select_shadow_path(paged, true) == ShadowPath::PagedAtlas);
    CHECK(select_shadow_path(paged, false) == ShadowPath::PagedAtlas);
}

TEST_CASE(lux_candidate_gathering_matches_cluster_assignment) {
    const renderer::cluster::ClusterGridDesc desc;
    const Mat4 projection = test_projection();
    const Mat4 view = Mat4::translation({0.0f, 0.0f, 0.0f});
    const std::vector<Light> lights = make_lights(120, 0x1234u);
    const std::vector<renderer::cluster::ClusterLight> view_lights = to_view_lights(lights, view);

    std::vector<renderer::cluster::ClusterAabb> aabbs(desc.cluster_count());
    renderer::cluster::build_cluster_aabbs(desc, projection, aabbs);

    std::vector<renderer::cluster::ClusterRange> ranges(desc.cluster_count());
    std::vector<u32> indices(desc.cluster_count() * renderer::cluster::kMaxLightsPerCluster);
    renderer::cluster::ClusterStats stats;
    renderer::cluster::assign_lights_cpu(desc, aabbs, view_lights, ranges, indices, stats);

    u32 checked = 0;
    for (u32 cluster = 0; cluster < desc.cluster_count(); ++cluster) {
        if (ranges[cluster].count == 0) {
            continue;
        }
        const CandidateList candidates = gather_cluster_candidates(view_lights, aabbs[cluster]);
        CHECK(candidates.count == ranges[cluster].count);
        CHECK(candidates.dropped == 0u);
        for (u32 entry = 0; entry < candidates.count; ++entry) {
            CHECK(candidates.lights[entry] == indices[ranges[cluster].offset + entry]);
        }
        ++checked;
    }
    CHECK(checked > 0u);
}

TEST_CASE(lux_candidate_list_dedup_and_overflow) {
    // 40 overlapping lights all reach the same box. The list keeps the first 8 unique indices and
    // counts the rest as overflow; no duplicate index may appear.
    renderer::cluster::ClusterAabb box;
    box.min_point = Vec4(-1.0f, -1.0f, -1.0f, 0.0f);
    box.max_point = Vec4(1.0f, 1.0f, 1.0f, 0.0f);
    std::vector<renderer::cluster::ClusterLight> lights;
    for (u32 index = 0; index < 40; ++index) {
        lights.push_back(renderer::cluster::make_point_light(
            Vec3{static_cast<f32>(index) * 0.01f, 0.0f, 0.0f}, 4.0f));
    }

    const CandidateList candidates = gather_cluster_candidates(lights, box, 8);
    CHECK(candidates.count == 8u);
    CHECK(candidates.dropped == 32u);
    for (u32 a = 0; a < candidates.count; ++a) {
        CHECK(candidates.lights[a] == a);
        for (u32 b = a + 1u; b < candidates.count; ++b) {
            CHECK(candidates.lights[a] != candidates.lights[b]);
        }
    }

    // A zero-range light reaches nothing, and an empty box/list is stable.
    renderer::cluster::ClusterLight dead = renderer::cluster::make_point_light({0.0f, 0.0f, 0.0f}, 0.0f);
    CHECK(!renderer::cluster::light_reaches_aabb(dead, box));
    const CandidateList empty = gather_cluster_candidates({}, box);
    CHECK(empty.count == 0u);
    CHECK(empty.dropped == 0u);
}

TEST_CASE(lux_estimator_matches_analytic) {
    const std::vector<Light> lights = make_lights(64, 0xBEEFu);
    std::vector<u32> candidates(64);
    for (u32 index = 0; index < candidates.size(); ++index) {
        candidates[index] = index;
    }
    const Surface surface = make_surface();
    const Vec3 reference = estimate_analytic(lights, candidates, surface);
    const f32 reference_luminance = luminance(reference);
    REQUIRE(reference_luminance > 1.0e-4f);

    const Budget budget = clamp_budget(8);
    Vec3 sum = Vec3::zero();
    constexpr u32 kFrames = 2048;
    for (u32 frame = 0; frame < kFrames; ++frame) {
        sum += estimate_stochastic(lights, candidates, surface, budget.lights_per_pixel,
                                   0x51ED2701u, frame, 17u + frame % 7u);
    }
    const Vec3 mean = sum / static_cast<f32>(kFrames);
    const f32 relative_error = std::fabs(luminance(mean) - reference_luminance) /
                               std::max(reference_luminance, 1.0e-5f);
    CHECK_NEAR(relative_error, 0.0f, 0.02f);
    CHECK(std::fabs(mean.x - reference.x) / std::max(reference.x, 1.0e-4f) < 0.08f);
}

TEST_CASE(lux_estimator_exact_when_within_budget) {
    const std::vector<Light> lights = make_lights(12, 0x77u);
    std::vector<u32> candidates = {0u, 3u, 5u, 7u, 11u};
    const Surface surface = make_surface();
    const Vec3 reference = estimate_analytic(lights, candidates, surface);

    EstimatorStats stats;
    const Vec3 estimate = estimate_stochastic(lights, candidates, surface, 16u, 1u, 2u, 3u,
                                              kDefaultFireflyClamp, &stats);
    CHECK(stats.candidate_count == candidates.size());
    CHECK(stats.evaluated_count == candidates.size());
    CHECK(stats.clamped_count == 0u);
    CHECK(std::fabs(estimate.x - reference.x) < 1.0e-5f);
    CHECK(std::fabs(estimate.y - reference.y) < 1.0e-5f);
    CHECK(std::fabs(estimate.z - reference.z) < 1.0e-5f);
}

TEST_CASE(lux_firefly_bound) {
    std::vector<Light> lights;
    // One pathological light dominates the importance distribution; the rest are dim.
    Light bright;
    bright.position = {0.0f, 3.0f, -1.0f};
    bright.color = {1.0f, 0.98f, 0.95f};
    bright.intensity = 5000.0f;
    bright.range = 12.0f;
    lights.push_back(bright);
    for (u32 index = 0; index < 31; ++index) {
        Light dim;
        dim.position = {static_cast<f32>(index) * 0.3f - 4.6f, 2.7f, -3.0f};
        dim.color = {0.2f, 0.4f, 0.6f};
        dim.intensity = 1.0f;
        dim.range = 6.0f;
        lights.push_back(dim);
    }
    std::vector<u32> candidates(32);
    for (u32 index = 0; index < candidates.size(); ++index) {
        candidates[index] = index;
    }
    const Surface surface = make_surface();
    const f32 total_weight = [&]() {
        f32 total = 0.0f;
        for (const u32 index : candidates) {
            total += light_weight(lights[index], surface);
        }
        return total;
    }();
    REQUIRE(total_weight > 0.0f);

    const f32 bound = kDefaultFireflyClamp * total_weight;
    for (u32 frame = 0; frame < 128; ++frame) {
        EstimatorStats stats;
        const Vec3 estimate = estimate_stochastic(lights, candidates, surface, 4u, 0x51ED2701u,
                                                  frame, 0u, kDefaultFireflyClamp, &stats);
        CHECK(stats.evaluated_count == 4u);
        CHECK(luminance(estimate) <= bound * 1.001f);
    }
}

TEST_CASE(lux_determinism_fixed_seed) {
    // Two comparable lights on the same side of the surface: with a budget of one sample the
    // per-frame stratum offset can pick either light, so reseeding is observable.
    std::vector<Light> lights;
    Light left;
    left.position = {-2.0f, 3.0f, 0.0f};
    left.color = {1.0f, 0.9f, 0.8f};
    left.intensity = 12.0f;
    left.range = 10.0f;
    Light right;
    right.position = {2.0f, 3.0f, 0.0f};
    right.color = {0.8f, 0.9f, 1.0f};
    right.intensity = 12.0f;
    right.range = 10.0f;
    lights.push_back(left);
    lights.push_back(right);
    const std::vector<u32> candidates = {0u, 1u};
    const Surface surface = make_surface();

    const Vec3 first = estimate_stochastic(lights, candidates, surface, 1u, 0x51ED2701u, 9u, 1234u);
    const Vec3 second = estimate_stochastic(lights, candidates, surface, 1u, 0x51ED2701u, 9u, 1234u);
    CHECK(first.x == second.x);
    CHECK(first.y == second.y);
    CHECK(first.z == second.z);
    CHECK(luminance(first) > 0.0f);

    // Reseeding per frame must eventually change the selected light for this pixel.
    bool changed = false;
    for (u32 frame = 10u; frame < 26u && !changed; ++frame) {
        const Vec3 next =
            estimate_stochastic(lights, candidates, surface, 1u, 0x51ED2701u, frame, 1234u);
        changed = std::fabs(first.x - next.x) > 1.0e-7f ||
                  std::fabs(first.y - next.y) > 1.0e-7f ||
                  std::fabs(first.z - next.z) > 1.0e-7f;
    }
    CHECK(changed);

    // The hash is pinned so a CPU/GPU stream divergence is caught.
    CHECK(rng_hash(0x51ED2701u, 0u, 0u, 0u) == 0xD35120DAu);
}

TEST_CASE(lux_temporal_stability) {
    // A static pixel observed through a slightly noisy local neighbourhood. The temporal filter
    // must cut the frame-to-frame variance by at least 3x over a 128-frame window.
    const f32 truth = 2.5f;
    const f32 noise = 0.9f;
    const TemporalParams params;
    Vec3 history = Vec3(truth, truth, truth);
    std::vector<f32> raw_values;
    std::vector<f32> resolved_values;
    u32 state = 0x12345678u;
    for (u32 frame = 0; frame < 256; ++frame) {
        state = state * 1664525u + 1013904223u;
        const f32 sample = (static_cast<f32>(state >> 8) / 16777216.0f - 0.5f) * 2.0f * noise + truth;
        const Vec3 current(sample, sample, sample);
        // Neighbourhood spans the visible noise extent, like the 3x3 spatial filter.
        const Vec3 minimum(truth - noise, truth - noise, truth - noise);
        const Vec3 maximum(truth + noise, truth + noise, truth + noise);
        const f32 alpha = temporal_alpha(5.0f, 5.0f, 1.0f, 0.0f, true, params);
        const Vec3 resolved = denoise_temporal(history, current, minimum, maximum, alpha);
        history = resolved;
        if (frame >= 128u) {
            raw_values.push_back(sample);
            resolved_values.push_back(resolved.x);
        }
    }

    const auto stddev = [](const std::vector<f32>& values) {
        f32 mean = 0.0f;
        for (const f32 value : values) {
            mean += value;
        }
        mean /= static_cast<f32>(values.size());
        f32 variance = 0.0f;
        for (const f32 value : values) {
            variance += (value - mean) * (value - mean);
        }
        return std::sqrt(variance / static_cast<f32>(values.size()));
    };
    const f32 raw_stddev = stddev(raw_values);
    const f32 resolved_stddev = stddev(resolved_values);
    CHECK(raw_stddev > 0.2f);
    CHECK(resolved_stddev < raw_stddev * 0.33f);
    CHECK(std::fabs(resolved_values.back() - truth) < 1.5f);
}

TEST_CASE(lux_temporal_reprojection_alpha) {
    const TemporalParams params;
    CHECK(temporal_alpha(5.0f, 5.0f, 1.0f, 0.0f, true, params) == params.base_alpha);
    CHECK(temporal_alpha(5.0f, 5.0f, 1.0f, 0.0f, false, params) == 1.0f);
    CHECK(temporal_alpha(5.0f, 6.0f, 1.0f, 0.0f, true, params) == params.disocclusion_alpha);
    CHECK(temporal_alpha(5.0f, 5.0f, 0.2f, 0.0f, true, params) == params.disocclusion_alpha);
    CHECK(temporal_alpha(5.0f, 5.0f, 1.0f, 40.0f, true, params) > params.base_alpha);

    const Vec3 history(1.0f, 1.0f, 1.0f);
    const Vec3 current(3.0f, 3.0f, 3.0f);
    const Vec3 minimum(0.0f, 0.0f, 0.0f);
    const Vec3 maximum(1.0f, 1.0f, 1.0f);
    const Vec3 resolved = denoise_temporal(history, current, minimum, maximum, 0.5f);
    // The history is outside the current neighbourhood and is clamped towards it.
    CHECK(resolved.x >= 0.5f && resolved.x <= 2.0f);
}

TEST_CASE(lux_zero_candidate_and_zero_weight_paths) {
    const Surface surface = make_surface();
    EstimatorStats stats;
    CHECK(estimate_stochastic({}, {}, surface, 16u, 1u, 0u, 0u, kDefaultFireflyClamp, &stats).x ==
          0.0f);
    CHECK(stats.candidate_count == 0u);
    CHECK(stats.evaluated_count == 0u);

    // A light behind the surface contributes nothing and the estimator returns black.
    Light behind;
    behind.position = surface.position - surface.normal * 3.0f;
    behind.intensity = 50.0f;
    behind.range = 10.0f;
    const std::array<Light, 1> lights = {behind};
    const std::array<u32, 1> candidates = {0u};
    CHECK(estimate_stochastic(lights, candidates, surface, 1u, 1u, 0u, 0u).x == 0.0f);
}

TEST_CASE(lux_light_key_is_content_stable) {
    Light light;
    light.position = {1.0f, 2.0f, -3.0f};
    light.color = {0.9f, 0.4f, 0.2f};
    light.intensity = 7.5f;
    light.range = 6.0f;
    light.type = static_cast<u32>(LightType::Spot);
    light.direction = normalize(Vec3{0.2f, -1.0f, 0.4f});
    light.inner_cos = std::cos(0.2f);
    light.outer_cos = std::cos(0.54f);

    const Light copy = light;
    CHECK(light_key(light) == light_key(copy));

    Light moved = light;
    moved.position.x += 0.001f;
    CHECK(light_key(light) != light_key(moved));

    Light brighter = light;
    brighter.intensity *= 1.5f;
    CHECK(light_key(light) != light_key(brighter));

    // A sign-only zero change is not a different light.
    Light zero = light;
    zero.position.x = -0.0f;
    Light positive = light;
    positive.position.x = 0.0f;
    CHECK(light_key(zero) == light_key(positive));
}

TEST_CASE(lux_canonical_order_is_permutation_invariant) {
    const std::vector<Light> lights = make_lights(64, 0xCAFEu);
    const std::vector<u32> order = canonical_light_order(lights);
    REQUIRE(order.size() == lights.size());
    for (usize index = 1; index < order.size(); ++index) {
        CHECK(light_key(lights[order[index - 1]]) <= light_key(lights[order[index]]));
    }

    // Reverse the input. The key sequence chosen by the canonical order must not change.
    std::vector<Light> reversed(lights.rbegin(), lights.rend());
    const std::vector<u32> reversed_order = canonical_light_order(reversed);
    REQUIRE(reversed_order.size() == order.size());
    for (usize index = 0; index < order.size(); ++index) {
        CHECK(light_key(lights[order[index]]) == light_key(reversed[reversed_order[index]]));
    }
}

TEST_CASE(lux_estimator_is_permutation_invariant) {
    const std::vector<Light> lights = make_lights(48, 0x0BADu);
    std::vector<u32> candidates(lights.size());
    for (u32 index = 0; index < candidates.size(); ++index) {
        candidates[index] = index;
    }
    const Surface surface = make_surface();

    // Reverse both arrays. The estimator canonicalises candidates by light key, so every frame
    // must produce the same contribution.
    std::vector<Light> permuted(lights.rbegin(), lights.rend());
    std::vector<u32> permuted_candidates(candidates.rbegin(), candidates.rend());

    for (u32 frame = 0; frame < 16; ++frame) {
        const Vec3 direct = estimate_stochastic(lights, candidates, surface, 4u, 0x51ED2701u,
                                                frame, 99u + frame);
        const Vec3 shuffled = estimate_stochastic(permuted, permuted_candidates, surface, 4u,
                                                  0x51ED2701u, frame, 99u + frame);
        CHECK(std::fabs(direct.x - shuffled.x) < 1.0e-6f);
        CHECK(std::fabs(direct.y - shuffled.y) < 1.0e-6f);
        CHECK(std::fabs(direct.z - shuffled.z) < 1.0e-6f);
    }
}

TEST_CASE(lux_sample_tier_quality_cost_table) {
    const SampleTierCost one = sample_tier_cost(SampleTier::One);
    const SampleTierCost two = sample_tier_cost(SampleTier::Two);
    const SampleTierCost four = sample_tier_cost(SampleTier::Four);
    const SampleTierCost eight = sample_tier_cost(SampleTier::Eight);
    CHECK(one.samples == 1u && two.samples == 2u && four.samples == 4u && eight.samples == 8u);
    CHECK(one.relative_cost == 1.0f);
    CHECK(two.relative_cost == 2.0f);
    CHECK(four.relative_cost == 4.0f);
    CHECK(eight.relative_cost == 8.0f);
    CHECK_NEAR(one.relative_error, 1.0f, 1.0e-6f);
    CHECK_NEAR(two.relative_error, 0.70710678f, 1.0e-5f);
    CHECK_NEAR(four.relative_error, 0.5f, 1.0e-6f);
    CHECK_NEAR(eight.relative_error, 0.35355339f, 1.0e-5f);

    CHECK(clamp_sample_tier(0u) == SampleTier::One);
    CHECK(clamp_sample_tier(1u) == SampleTier::One);
    CHECK(clamp_sample_tier(3u) == SampleTier::Two);
    CHECK(clamp_sample_tier(7u) == SampleTier::Four);
    CHECK(clamp_sample_tier(8u) == SampleTier::Eight);
    CHECK(clamp_sample_tier(64u) == SampleTier::Eight);
    CHECK(budget_tier(3u) == SampleTier::Two);
    CHECK(budget_tier(16u) == SampleTier::Eight);
}

TEST_CASE(lux_selected_light_preserves_visibility) {
    // Two comparable lights on the same side of the surface. One is shadowed to 15%, the other is
    // fully lit. A one-sample estimator must multiply whichever light it picks by that light's own
    // visibility; a shadow term may not leak to the other light or disappear from the sampled one.
    Light shadowed;
    shadowed.position = {-2.0f, 3.0f, 0.0f};
    shadowed.color = {1.0f, 0.9f, 0.8f};
    shadowed.intensity = 10.0f;
    shadowed.range = 10.0f;
    Light lit;
    lit.position = {2.0f, 3.0f, 0.0f};
    lit.color = {0.8f, 0.9f, 1.0f};
    lit.intensity = 10.0f;
    lit.range = 10.0f;
    const std::array<Light, 2> lights = {shadowed, lit};
    const std::array<u32, 2> candidates = {0u, 1u};
    const std::array<f32, 2> visibility = {0.15f, 1.0f};
    const Surface surface = make_surface();

    bool sampled_shadowed = false;
    bool sampled_lit = false;
    for (u32 frame = 0; frame < 256; ++frame) {
        const std::vector<SampleSelection> selection =
            select_importance_samples(lights, candidates, surface, 1u, 0x51ED2701u, frame, 7u);
        REQUIRE(selection.size() == 1u);
        const u32 selected = selection.front().light_index;
        sampled_shadowed = sampled_shadowed || selected == 0u;
        sampled_lit = sampled_lit || selected == 1u;

        Vec3 expected = evaluate_light(lights[selected], surface) * selection.front().scale;
        expected *= visibility[selected];
        const Vec3 estimate = estimate_stochastic(lights, candidates, surface, 1u, 0x51ED2701u,
                                                  frame, 7u, kDefaultFireflyClamp, nullptr,
                                                  visibility);
        CHECK(std::fabs(estimate.x - expected.x) < 1.0e-5f);
        CHECK(std::fabs(estimate.y - expected.y) < 1.0e-5f);
        CHECK(std::fabs(estimate.z - expected.z) < 1.0e-5f);
        if (selected == 0u) {
            CHECK(luminance(estimate) < luminance(evaluate_light(lights[0], surface) *
                                                  selection.front().scale) *
                                            0.5f);
        }
    }
    CHECK(sampled_shadowed);
    CHECK(sampled_lit);
}

TEST_CASE(lux_cluster_plan_matches_bruteforce_assignment) {
    const renderer::cluster::ClusterGridDesc desc;
    const Mat4 projection = test_projection();
    const Mat4 view = Mat4::translation({0.0f, 0.0f, 0.0f});
    const std::vector<Light> lights = make_lights(120, 0x2468u);
    const std::vector<renderer::cluster::ClusterLight> view_lights = to_view_lights(lights, view);
    const std::vector<u64> keys = light_keys(lights);

    std::vector<renderer::cluster::ClusterAabb> aabbs(desc.cluster_count());
    renderer::cluster::build_cluster_aabbs(desc, projection, aabbs);

    std::vector<renderer::cluster::ClusterRange> ranges(desc.cluster_count());
    std::vector<u32> indices(desc.cluster_count() * renderer::cluster::kMaxLightsPerCluster);
    renderer::cluster::ClusterStats stats;
    renderer::cluster::assign_lights_cpu(desc, aabbs, view_lights, ranges, indices, stats);

    const ClusterPlan plan = build_cluster_plan(desc, aabbs, view_lights, keys);
    REQUIRE(plan.valid());
    CHECK(plan.stats.candidate_pairs == stats.light_index_count);
    CHECK(plan.stats.per_cluster_dropped == 0u);
    CHECK(plan.stats.budget_dropped == 0u);

    u32 checked = 0;
    for (u32 cluster = 0; cluster < desc.cluster_count(); ++cluster) {
        CHECK(plan.ranges[cluster].count == ranges[cluster].count);
        std::vector<u32> expected;
        for (u32 entry = 0; entry < ranges[cluster].count; ++entry) {
            expected.push_back(light_key(lights[indices[ranges[cluster].offset + entry]]));
        }
        std::vector<u32> actual;
        for (u32 entry = 0; entry < plan.ranges[cluster].count; ++entry) {
            actual.push_back(light_key(lights[plan.indices[plan.ranges[cluster].offset + entry]]));
        }
        std::sort(expected.begin(), expected.end());
        std::sort(actual.begin(), actual.end());
        CHECK(actual == expected);
        if (plan.ranges[cluster].count > 0) {
            ++checked;
        }
    }
    CHECK(checked > 0u);
}

TEST_CASE(lux_cluster_plan_bounds_and_ordering) {
    const renderer::cluster::ClusterGridDesc desc;
    const Mat4 view = Mat4::translation({0.0f, 0.0f, 0.0f});
    const std::vector<Light> lights = make_lights(256, 0x1357u);
    const std::vector<renderer::cluster::ClusterLight> view_lights = to_view_lights(lights, view);
    const std::vector<u64> keys = light_keys(lights);
    std::vector<renderer::cluster::ClusterAabb> aabbs(desc.cluster_count());
    renderer::cluster::build_cluster_aabbs(desc, test_projection(), aabbs);

    const ClusterPlan plan = build_cluster_plan(desc, aabbs, view_lights, keys);
    REQUIRE(plan.valid());
    CHECK(plan.stats.stored_indices == plan.indices.size());
    CHECK(plan.stats.index_bytes == static_cast<u64>(plan.indices.size()) * sizeof(u32));
    CHECK(plan.stats.index_bytes <= kDefaultClusterIndexBytes);
    CHECK(plan.stats.per_cluster_dropped == 0u);

    for (u32 cluster = 0; cluster < desc.cluster_count(); ++cluster) {
        const renderer::cluster::ClusterRange& range = plan.ranges[cluster];
        CHECK(range.count <= renderer::cluster::kMaxLightsPerCluster);
        CHECK(static_cast<u64>(range.offset) + range.count <= plan.indices.size());
        u32 previous_key = 0;
        bool first = true;
        for (u32 entry = 0; entry < range.count; ++entry) {
            const u32 index = plan.indices[range.offset + entry];
            CHECK(index < view_lights.size());
            CHECK(renderer::cluster::light_reaches_aabb(view_lights[index], aabbs[cluster]));
            if (!first) {
                CHECK(previous_key < keys[index]);
            }
            previous_key = keys[index];
            first = false;
            for (u32 other = entry + 1u; other < range.count; ++other) {
                CHECK(index != plan.indices[range.offset + other]);
            }
        }
    }
}

TEST_CASE(lux_cluster_plan_per_cluster_cap_and_budget) {
    const renderer::cluster::ClusterGridDesc desc;
    const Mat4 view = Mat4::translation({0.0f, 0.0f, 0.0f});
    std::vector<Light> lights = make_lights(200, 0x9753u);
    // A dense pocket guarantees the per-cluster cap is exercised: forty overlapping lights at the
    // same point land in the same cluster(s) near the camera.
    for (u32 index = 0; index < 40u; ++index) {
        Light dense;
        dense.position = {0.0f, 2.0f, -5.0f};
        dense.color = {0.7f, 0.5f, 0.3f};
        dense.intensity = 6.0f + static_cast<f32>(index) * 0.01f;
        dense.range = 6.0f;
        lights.push_back(dense);
    }
    const std::vector<renderer::cluster::ClusterLight> view_lights = to_view_lights(lights, view);
    const std::vector<u64> keys = light_keys(lights);
    std::vector<renderer::cluster::ClusterAabb> aabbs(desc.cluster_count());
    renderer::cluster::build_cluster_aabbs(desc, test_projection(), aabbs);

    // Per-cluster cap: the plan keeps the highest-importance lights and counts the rest.
    const ClusterPlan capped = build_cluster_plan(desc, aabbs, view_lights, keys,
                                                  plan_config(kDefaultClusterIndexBytes, 8u));
    REQUIRE(capped.valid());
    CHECK(capped.stats.per_cluster_dropped > 0u);
    for (const renderer::cluster::ClusterRange& range : capped.ranges) {
        CHECK(range.count <= 8u);
    }

    // Global memory budget: a 16-entry list must be honoured exactly, with deterministic drops.
    constexpr u64 kBudgetBytes = 16u * sizeof(u32);
    const ClusterPlan tiny =
        build_cluster_plan(desc, aabbs, view_lights, keys, plan_config(kBudgetBytes, 64u));
    REQUIRE(tiny.valid());
    CHECK(tiny.indices.size() == 16u);
    CHECK(tiny.stats.index_bytes == kBudgetBytes);
    CHECK(tiny.stats.index_capacity == 16u);
    CHECK(tiny.stats.budget_dropped > 0u);
    CHECK(tiny.stats.stored_indices == 16u);

    const ClusterPlan tiny_again =
        build_cluster_plan(desc, aabbs, view_lights, keys, plan_config(kBudgetBytes, 64u));
    CHECK(tiny.indices == tiny_again.indices);
    for (u32 cluster = 0; cluster < desc.cluster_count(); ++cluster) {
        CHECK(tiny.ranges[cluster].offset == tiny_again.ranges[cluster].offset);
        CHECK(tiny.ranges[cluster].count == tiny_again.ranges[cluster].count);
    }

    // Zero budget stores nothing but still reports the overlaps it rejected. The per-cluster cap
    // is raised so this isolates the global budget from the cap accounting.
    const ClusterPlan none =
        build_cluster_plan(desc, aabbs, view_lights, keys, plan_config(0u, 1024u));
    CHECK(none.indices.empty());
    CHECK(none.stats.budget_dropped == none.stats.candidate_pairs);
}

TEST_CASE(lux_cluster_plan_evicts_by_importance) {
    const renderer::cluster::ClusterGridDesc desc;
    const Mat4 view = Mat4::translation({0.0f, 0.0f, 0.0f});
    const std::vector<Light> lights = make_lights(240, 0x55AAu);
    const std::vector<renderer::cluster::ClusterLight> view_lights = to_view_lights(lights, view);
    const std::vector<u64> keys = light_keys(lights);
    std::vector<renderer::cluster::ClusterAabb> aabbs(desc.cluster_count());
    renderer::cluster::build_cluster_aabbs(desc, test_projection(), aabbs);

    f32 best_importance = -1.0f;
    for (u32 cluster = 0; cluster < desc.cluster_count(); ++cluster) {
        for (const renderer::cluster::ClusterLight& light : view_lights) {
            if (!renderer::cluster::light_reaches_aabb(light, aabbs[cluster])) {
                continue;
            }
            best_importance =
                std::max(best_importance, cluster_light_importance(light, aabbs[cluster]));
        }
    }
    REQUIRE(best_importance > 0.0f);

    // A one-entry global budget must keep the highest-importance overlap in the frame, not the
    // first one encountered. This is the eviction rule the docs promise.
    const ClusterPlan one =
        build_cluster_plan(desc, aabbs, view_lights, keys, plan_config(sizeof(u32), 64u));
    REQUIRE(one.indices.size() == 1u);
    CHECK(one.stats.index_bytes == sizeof(u32));
    u32 kept_cluster = 0;
    for (u32 cluster = 0; cluster < desc.cluster_count(); ++cluster) {
        if (one.ranges[cluster].count > 0) {
            kept_cluster = cluster;
            break;
        }
    }
    const u32 kept_light = one.indices[0];
    const f32 kept_importance = cluster_light_importance(view_lights[kept_light], aabbs[kept_cluster]);
    CHECK(std::fabs(kept_importance - best_importance) <=
          std::max(best_importance, 1.0f) * 1.0e-5f);
}

TEST_CASE(lux_cluster_plan_is_permutation_invariant) {
    const renderer::cluster::ClusterGridDesc desc;
    const Mat4 view = Mat4::translation({0.0f, 0.0f, 0.0f});
    const std::vector<Light> lights = make_lights(96, 0xAA55u);
    const std::vector<renderer::cluster::ClusterLight> view_lights = to_view_lights(lights, view);
    const std::vector<u64> keys = light_keys(lights);
    std::vector<renderer::cluster::ClusterAabb> aabbs(desc.cluster_count());
    renderer::cluster::build_cluster_aabbs(desc, test_projection(), aabbs);

    std::vector<Light> reversed_lights(lights.rbegin(), lights.rend());
    std::vector<renderer::cluster::ClusterLight> reversed_view(view_lights.rbegin(), view_lights.rend());
    const std::vector<u64> reversed_keys = light_keys(reversed_lights);

    const ClusterPlan direct = build_cluster_plan(desc, aabbs, view_lights, keys,
                                                  plan_config(kDefaultClusterIndexBytes, 32u));
    const ClusterPlan permuted =
        build_cluster_plan(desc, aabbs, reversed_view, reversed_keys,
                           plan_config(kDefaultClusterIndexBytes, 32u));
    REQUIRE(direct.ranges.size() == permuted.ranges.size());
    for (u32 cluster = 0; cluster < desc.cluster_count(); ++cluster) {
        CHECK(direct.ranges[cluster].count == permuted.ranges[cluster].count);
        for (u32 entry = 0; entry < direct.ranges[cluster].count; ++entry) {
            const u32 direct_key =
                keys[direct.indices[direct.ranges[cluster].offset + entry]];
            const u32 permuted_key =
                reversed_keys[permuted.indices[permuted.ranges[cluster].offset + entry]];
            CHECK(direct_key == permuted_key);
        }
    }
}

TEST_CASE(lux_cluster_plan_empty_and_invalid_inputs) {
    const renderer::cluster::ClusterGridDesc desc;
    std::vector<renderer::cluster::ClusterAabb> aabbs(desc.cluster_count());
    renderer::cluster::build_cluster_aabbs(desc, test_projection(), aabbs);

    const ClusterPlan empty = build_cluster_plan(desc, aabbs, {}, {});
    CHECK(empty.valid());
    CHECK(empty.indices.empty());
    CHECK(empty.stats.candidate_pairs == 0u);
    CHECK(empty.stats.index_bytes == 0u);

    renderer::cluster::ClusterGridDesc invalid;
    invalid.tiles_x = 0;
    const ClusterPlan missing = build_cluster_plan(invalid, aabbs, {}, {});
    CHECK(!missing.valid());

    // A short AABB span must fail closed rather than read past the end.
    const ClusterPlan no_boxes = build_cluster_plan(desc, {}, {}, {});
    CHECK(!no_boxes.valid());
}
