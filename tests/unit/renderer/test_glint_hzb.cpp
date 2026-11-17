// test_glint_hzb.cpp - part of tests/unit/renderer/test_glint.cpp, split out by the
// module-layout split lane. The moved cases are verbatim and the shared helpers come
// from test_glint_shared.h.

#include "whale/renderer/FrameGraph.h"
#include "whale/renderer/Glint.h"
#include "whale/renderer/LightDirection.h"
#include "whale/rhi/Device.h"
#include "unit/rhi/gpu_test_context.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace whale;

#include "unit/renderer/test_glint_shared.h"

TEST_CASE(glint_clamp_tightness_bounds_outliers) {
    using namespace renderer;
    GlintVolume volume;
    volume.origin = {-2.0f, -2.0f, -2.0f};
    volume.extent = {4.0f, 4.0f, 4.0f};
    volume.dims = {4, 4, 4};
    volume.rays = 32;
    volume.update_budget = 64;
    const u32 probes = volume.probe_count();
    std::vector<Vec3> irradiance(probes * 64u, Vec3{0.4f, 0.4f, 0.4f});
    std::vector<u8> validity(probes, 1u);
    // One neighbour carries a 100x outlier. The bounds must include it, and the clamp must stop a
    // blended texel from following it past the expanded envelope.
    const u32 outlier = volume.index(2, 1, 1);
    irradiance[static_cast<usize>(outlier) * 64u] = Vec3{40.0f, 40.0f, 40.0f};
    const Vec3 camera{0.0f, 0.0f, 0.0f};
    const u32 centre = volume.index(1, 1, 1);
    const GlintProbeBounds bounds =
        glint_compute_probe_bounds_cpu(volume, irradiance, validity, centre, camera);
    REQUIRE(bounds.valid);
    CHECK(bounds.maximum.x >= 40.0f);
    CHECK_NEAR(bounds.minimum.x, 0.4f, 1.0e-5);

    const Vec3 outlier_value{1000.0f, -1000.0f, 0.4f};
    const Vec3 exact = glint_clamp_to_bounds_cpu(outlier_value, bounds, 0.0f);
    const Vec3 loose = glint_clamp_to_bounds_cpu(outlier_value, bounds, 0.5f);
    const f32 span = bounds.maximum.x - bounds.minimum.x;
    CHECK(exact.x <= bounds.maximum.x + 1.0e-4f);
    CHECK(loose.x <= bounds.maximum.x + span * 0.5f + 1.0e-4f);
    CHECK(loose.x > exact.x);
    CHECK(exact.y >= bounds.minimum.y - 1.0e-4f);
    CHECK(glint_clamp_to_bounds_cpu(Vec3{0.5f, 0.5f, 0.5f}, bounds, 0.0f).x == 0.5f);

    CHECK(glint_clamp_tightness(std::nanf("")) == kGlintClampExpand);
    CHECK(glint_clamp_tightness(-1.0f) == 0.0f);
    CHECK(glint_clamp_tightness(2.0f) == 1.0f);
    CHECK(glint_clamp_tightness(0.25f) == 0.25f);
    std::printf("    glint clamp tightness: range [%.3f, %.3f], exact %.3f, loose %.3f\n",
                static_cast<double>(bounds.minimum.x), static_cast<double>(bounds.maximum.x),
                static_cast<double>(exact.x), static_cast<double>(loose.x));
}

TEST_CASE(glint_adaptive_ray_budget_respects_cap) {
    using namespace renderer;
    const u32 base = 64u;
    const u32 flat = glint_adaptive_ray_budget_cpu(base, 0.0f, 1.0f, 1.0f, 20.0f);
    const u32 noisy = glint_adaptive_ray_budget_cpu(base, 0.25f, 1.0f, 1.0f, 1.0f);
    const u32 untraced = glint_adaptive_ray_budget_cpu(base, 0.0f, 0.0f, 0.0f, 1.0f);
    CHECK(flat >= base / 2u);
    CHECK(flat < base);
    CHECK(noisy <= base);
    CHECK(noisy >= flat);
    CHECK(untraced == base);
    f64 total = 0.0;
    for (u32 index = 0; index < 1000u; ++index) {
        const f32 variance = static_cast<f32>(index % 17u) / 17.0f;
        const f32 coverage = static_cast<f32>(index % 11u) / 11.0f;
        const u32 budget = glint_adaptive_ray_budget_cpu(base, variance, 1.0f, coverage,
                                                         static_cast<f32>(index % 30u));
        CHECK(budget >= base / 2u);
        CHECK(budget <= base);
        total += static_cast<f64>(budget);
    }
    CHECK(total <= static_cast<f64>(base) * 1000.0);
    std::printf("    glint adaptive rays: flat %u, noisy %u, untraced %u, mean %.2f\n", flat, noisy,
                untraced, total / 1000.0);
}

TEST_CASE(glint_confidence_weight_is_monotonic) {
    using namespace renderer;
    const f32 low = glint_probe_confidence_cpu(0.0001f, 1.0f);
    const f32 mid = glint_probe_confidence_cpu(0.01f, 1.0f);
    const f32 high = glint_probe_confidence_cpu(0.5f, 1.0f);
    CHECK(low > mid);
    CHECK(mid > high);
    CHECK(low <= 1.0f);
    CHECK(high >= 0.0f);
    CHECK(glint_confidence_weight_cpu(0.5f, high, false) == 0.5f);
    CHECK(glint_confidence_weight_cpu(0.5f, high, true) < 0.5f);
}

TEST_CASE(glint_hzb_traversal_matches_bruteforce) {
    using namespace renderer;
    constexpr u32 kWidth = 160;
    constexpr u32 kHeight = 90;
    std::vector<f32> depth(static_cast<usize>(kWidth) * kHeight, 1.0f);
    // Slanted floor and a vertical wall at x = 80..92. Rays travel left to right.
    for (u32 y = 0; y < kHeight; ++y) {
        for (u32 x = 0; x < kWidth; ++x) {
            f32 value = 1.0f;
            if (y >= 20u && y < 70u && x >= 80u && x < 92u) {
                value = 0.55f; // wall
            } else if (y >= 60u) {
                value = 0.8f; // floor
            }
            depth[static_cast<usize>(y) * kWidth + x] = value;
        }
    }
    const GlintHzb hzb = glint_hzb_build_cpu(kWidth, kHeight, depth);
    REQUIRE(hzb.levels.size() > 4u);
    CHECK(hzb.levels.front().width == kWidth);
    CHECK(hzb.levels.back().width == 1u);
    for (usize index = 1; index < hzb.levels.size(); ++index) {
        CHECK(hzb.levels[index].width <= hzb.levels[index - 1].width);
    }
    u32 hits = 0;
    u32 mismatches = 0;
    u32 misses = 0;
    for (u32 row = 0; row < 12u; ++row) {
        const f32 y = (24.0f + static_cast<f32>(row) * 3.5f) / static_cast<f32>(kHeight);
        const Vec2 start{0.05f, y};
        const Vec2 end{0.95f, y + 0.02f};
        f32 brute_t = 1.0f;
        const bool brute = glint_screen_trace_bruteforce_cpu(depth, kWidth, kHeight, start, end,
                                                             0.3f, 0.7f, kGlintHzbThickness,
                                                             brute_t);
        f32 hzb_t = 1.0f;
        u32 steps = 0;
        const bool hierarchical =
            glint_hzb_traverse_cpu(hzb, start, end, 0.3f, 0.7f, kGlintHzbThickness, hzb_t, steps);
        CHECK(steps > 0u);
        if (brute) {
            ++hits;
            if (!hierarchical) {
                ++misses;
            } else if (std::fabs(hzb_t - brute_t) > 0.08f) {
                ++mismatches;
            }
        } else if (hierarchical) {
            ++mismatches;
        }
    }
    CHECK(hits > 0u);
    CHECK(misses == 0u);
    CHECK(mismatches <= 1u);
    std::printf("    glint HZB: %u rays, %u brute hits, %u HZB misses, %u t mismatches\n", 12u,
                hits, misses, mismatches);
}

TEST_CASE(glint_hzb_empty_pyramid_misses) {
    using namespace renderer;
    constexpr u32 kWidth = 64;
    constexpr u32 kHeight = 36;
    std::vector<f32> depth(static_cast<usize>(kWidth) * kHeight, 1.0f);
    const GlintHzb hzb = glint_hzb_build_cpu(kWidth, kHeight, depth);
    f32 t = 0.0f;
    u32 steps = 0;
    CHECK(!glint_hzb_traverse_cpu(hzb, Vec2{0.0f, 0.5f}, Vec2{1.0f, 0.5f}, 0.2f, 0.6f,
                                  kGlintHzbThickness, t, steps));
    CHECK(t == 1.0f);
}

