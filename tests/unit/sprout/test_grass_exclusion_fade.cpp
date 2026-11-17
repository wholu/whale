#include "whale/sprout/Nodes.h"

#include "test_framework.h"

#include <limits>
#include <vector>

using namespace whale;
using namespace whale::sprout;


// lines 3346-3356, 3360+, 3456-3459),. The helpers

// opt-in surface-sampler clearance mask uses.

namespace {

std::vector<Vec3> square_outline(f32 half = 2.0f) {
    return {Vec3{-half, 0.0f, -half}, Vec3{half, 0.0f, -half},
            Vec3{half, 0.0f, half}, Vec3{-half, 0.0f, half}};
}

} // namespace

TEST_CASE(sprout_grass_cut_strength_piecewise_linear) {
    // 1.0 at and below max_gap, linear ramp to 0.0 at fade_start, 0.0 beyond.
    CHECK_NEAR(grass_cut_strength(8.0f, 10.0f, 20.0f), 1.0, 1.0e-6);
    CHECK_NEAR(grass_cut_strength(10.0f, 10.0f, 20.0f), 1.0, 1.0e-6);
    CHECK_NEAR(grass_cut_strength(20.0f, 10.0f, 20.0f), 0.0, 1.0e-6);
    CHECK_NEAR(grass_cut_strength(31.0f, 10.0f, 20.0f), 0.0, 1.0e-6);
    CHECK_NEAR(grass_cut_strength(15.0f, 10.0f, 20.0f), 0.5, 1.0e-6);

    // L935: fade_start <= max_gap or non-finite is forced to 0 -> hard cut.
    CHECK_NEAR(grass_cut_strength(5.0f, 10.0f, 0.0f), 1.0, 1.0e-6);
    CHECK_NEAR(grass_cut_strength(10.0f, 10.0f, 0.0f), 1.0, 1.0e-6);
    CHECK_NEAR(grass_cut_strength(10.01f, 10.0f, 0.0f), 0.0, 1.0e-6);
    CHECK_NEAR(grass_cut_strength(5.0f, 10.0f, 10.0f), 1.0, 1.0e-6);
    CHECK_NEAR(grass_cut_strength(11.0f, 10.0f, 10.0f), 0.0, 1.0e-6);
    CHECK_NEAR(grass_cut_strength(5.0f, 10.0f, std::numeric_limits<f32>::infinity()),
               1.0, 1.0e-6);
    CHECK_NEAR(grass_cut_strength(11.0f, 10.0f, std::numeric_limits<f32>::quiet_NaN()),
               0.0, 1.0e-6);
}

TEST_CASE(sprout_grass_partial_cut_scales_square_about_centroid) {
    const std::vector<Vec3> square = square_outline();
    CHECK(grass_outline_visible(square));

    const std::vector<Vec3> half = grass_scale_outline(square, 0.5f);
    REQUIRE(half.size() == square.size());
    CHECK_NEAR(half[0].x, -1.0, 1.0e-6);
    CHECK_NEAR(half[0].z, -1.0, 1.0e-6);
    CHECK_NEAR(half[1].x, 1.0, 1.0e-6);
    CHECK_NEAR(half[2].z, 1.0, 1.0e-6);

    Vec3 center{0.0f, 0.0f, 0.0f};
    for (const Vec3& point : half) {
        center += point;
    }
    center = center / static_cast<f32>(half.size());
    CHECK_NEAR(center.x, 0.0, 1.0e-6);
    CHECK_NEAR(center.z, 0.0, 1.0e-6);

    // Full strength preserves the footprint; zero collapses it to the centroid.
    const std::vector<Vec3> full = grass_scale_outline(square, 1.0f);
    CHECK_NEAR(full[1].x, 2.0, 1.0e-6);
    CHECK_NEAR(full[2].z, 2.0, 1.0e-6);
    const std::vector<Vec3> none = grass_scale_outline(square, 0.0f);
    for (const Vec3& point : none) {
        CHECK_NEAR(point.x, 0.0, 1.0e-6);
        CHECK_NEAR(point.z, 0.0, 1.0e-6);
    }
    CHECK(grass_scale_outline({}, 0.5f).empty());
}

TEST_CASE(sprout_grass_concave_outline_rejected) {
    CHECK(grass_outline_visible(square_outline()));

    // L-shaped footprint in XZ: the inward corner reverses the winding.
    const std::vector<Vec3> concave = {
        Vec3{0.0f, 0.0f, 0.0f}, Vec3{4.0f, 0.0f, 0.0f}, Vec3{4.0f, 0.0f, 4.0f},
        Vec3{2.0f, 0.0f, 4.0f}, Vec3{2.0f, 0.0f, 2.0f}, Vec3{0.0f, 0.0f, 2.0f},
    };
    CHECK(!grass_outline_visible(concave));
    // Reversed winding must not change the verdict.
    std::vector<Vec3> reversed(concave.rbegin(), concave.rend());
    CHECK(!grass_outline_visible(reversed));

    // Fewer than three points is a degenerate polygon: nothing to partially cut.
    CHECK(grass_outline_visible({Vec3{0.0f, 0.0f, 0.0f}, Vec3{1.0f, 0.0f, 0.0f}}));
    CHECK(grass_outline_visible({}));
}

TEST_CASE(sprout_grass_exclusion_cache_keyed_and_bounded) {
    const std::vector<Vec3> square = square_outline();
    const u64 key = grass_exclusion_key(square, 0.0f, 10.0f, 20.0f);
    CHECK(key == grass_exclusion_key(square, 0.0f, 10.0f, 20.0f));
    CHECK(key != grass_exclusion_key(square, 1.0f, 10.0f, 20.0f)); // min_z
    CHECK(key != grass_exclusion_key(square, 0.0f, 11.0f, 20.0f)); // max_gap
    CHECK(key != grass_exclusion_key(square, 0.0f, 10.0f, 21.0f)); // fade_start
    CHECK(key != grass_exclusion_key(square_outline(3.0f), 0.0f, 10.0f, 20.0f));

    GrassExclusionCache cache;
    CHECK(cache.empty());
    CHECK(cache.size() == 0u);
    CHECK(cache.find(key) == nullptr);
    CHECK(cache.misses() == 1u);

    GrassExclusionCache::Answer answer;
    answer.convex = true;
    answer.min_z = 0.0f;
    const GrassExclusionCache::Answer& stored = cache.publish(key, answer);
    CHECK(stored.convex);
    CHECK(cache.size() == 1u);
    CHECK(cache.publishes() == 1u);

    // Unchanged footprint keeps the last answer (cache hit).
    const GrassExclusionCache::Answer* hit = cache.find(key);
    REQUIRE(hit != nullptr);
    CHECK(hit->convex);
    CHECK(cache.key() == key);
    CHECK(cache.hits() == 1u);

    // A new key replaces the single entry; the previous answer is gone and the
    // cache remains bounded no matter how many footprints are published.
    const u64 other_key = grass_exclusion_key(square, 5.0f, 30.0f, 40.0f);
    GrassExclusionCache::Answer other;
    other.convex = false;
    other.min_z = 5.0f;
    cache.publish(other_key, other);
    CHECK(cache.size() == 1u);
    CHECK(cache.publishes() == 2u);
    CHECK(cache.find(key) == nullptr);
    const GrassExclusionCache::Answer* other_hit = cache.find(other_key);
    REQUIRE(other_hit != nullptr);
    CHECK(!other_hit->convex);
    CHECK_NEAR(other_hit->min_z, 5.0, 1.0e-6);

    for (u32 index = 0; index < 128u; ++index) {
        const std::vector<Vec3> footprint = {
            Vec3{static_cast<f32>(index), 0.0f, 0.0f},
            Vec3{static_cast<f32>(index) + 1.0f, 0.0f, 0.0f},
            Vec3{static_cast<f32>(index) + 1.0f, 0.0f, 1.0f},
            Vec3{static_cast<f32>(index), 0.0f, 1.0f},
        };
        cache.publish(grass_exclusion_key(footprint, static_cast<f32>(index), 1.0f, 2.0f),
                      answer);
        CHECK(cache.size() == 1u);
    }

    cache.clear();
    CHECK(cache.empty());
    CHECK(cache.size() == 0u);
}
