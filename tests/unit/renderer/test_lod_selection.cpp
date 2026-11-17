#include "test_framework.h"

#include "whale/renderer/LodSelection.h"

#include <cmath>
#include <limits>
#include <vector>

using namespace whale;
using namespace whale::renderer;

namespace {

// A three-LOD chain in pixel units: full detail above 200 px, LOD 1 down to 60 px, LOD 2 below.
std::vector<LodLevel> sample_levels() {
    return {{200.0f, 0u}, {60.0f, 1u}, {0.0f, 2u}};
}

} // namespace

TEST_CASE(lod_chain_rejects_sizes_that_do_not_descend) {
    std::vector<LodLevel> bad = {{200.0f, 0u}, {250.0f, 1u}};
    LodChain chain;
    REQUIRE(!build_lod_chain(bad, chain));
    REQUIRE(chain.levels.empty());

    std::vector<LodLevel> equal = {{200.0f, 0u}, {200.0f, 1u}};
    REQUIRE(!build_lod_chain(equal, chain));

    std::vector<LodLevel> good = sample_levels();
    REQUIRE(build_lod_chain(good, chain));
    REQUIRE(chain.levels.size() == 3u);
    REQUIRE(chain.valid());
}

TEST_CASE(lod_projected_size_matches_a_pixel_diameter) {
    // 45 degree half field of view: tan = 1, so 2 * radius / distance * height is the pixel diameter.
    const f32 size = projected_screen_size(1.0f, 20.0f, 1.0f, 720.0f);
    REQUIRE(std::abs(size - (1.0f / 20.0f) * 720.0f) < 1e-3f);

    // A sphere at the camera plane covers the screen instead of projecting to infinity.
    const f32 near = projected_screen_size(1.0f, 0.0f, 1.0f, 720.0f);
    REQUIRE(std::isfinite(near));
    REQUIRE(near > 600.0f);

    // Degenerate inputs answer zero rather than a NaN that would poison a comparison downstream.
    REQUIRE(projected_screen_size(0.0f, 10.0f, 1.0f, 720.0f) == 0.0f);
    REQUIRE(projected_screen_size(1.0f, 10.0f, 0.0f, 720.0f) == 0.0f);
}

TEST_CASE(lod_selection_picks_by_size_and_stays_inside_the_hysteresis_band) {
    std::vector<LodLevel> levels = sample_levels();
    LodChain chain;
    REQUIRE(build_lod_chain(levels, chain));

    REQUIRE(select_lod(chain, 500.0f, 0u) == 0u);
    REQUIRE(select_lod(chain, 50.0f, 0u) == 2u);

    // Coming down from full detail, 190 px is inside the band around 200 (200 * 0.9 = 180), so it does not
    // swap: this is the pop that hysteresis exists to remove.
    REQUIRE(select_lod(chain, 190.0f, 0u, 0.1f) == 0u);
    REQUIRE(select_lod(chain, 170.0f, 0u, 0.1f) == 1u);
    // Climbing back needs to clear the upper edge (200 * 1.1 = 220) before the full-detail mesh returns.
    REQUIRE(select_lod(chain, 195.0f, 1u, 0.1f) == 1u);
    REQUIRE(select_lod(chain, 225.0f, 1u, 0.1f) == 0u);
}

TEST_CASE(lod_selection_without_hysteresis_swaps_at_the_boundary) {
    std::vector<LodLevel> levels = sample_levels();
    LodChain chain;
    REQUIRE(build_lod_chain(levels, chain));

    REQUIRE(select_lod(chain, 199.0f, 0u, 0.0f) == 1u);
    REQUIRE(select_lod(chain, 201.0f, 1u, 0.0f) == 0u);
}

TEST_CASE(lod_selection_clamps_a_stale_previous_choice) {
    std::vector<LodLevel> levels = sample_levels();
    LodChain chain;
    REQUIRE(build_lod_chain(levels, chain));

    // A chain that shrank between frames must not read past the end.
    REQUIRE(select_lod(chain, 1000.0f, 9u) == 0u);
    REQUIRE(select_lod(chain, 10.0f, 9u) == 2u);

    // An empty chain (one-LOD mesh) answers 0 instead of failing.
    LodChain empty;
    REQUIRE(select_lod(empty, 500.0f, 3u) == 0u);
    REQUIRE(lod_threshold(chain, 0u) == std::numeric_limits<f32>::infinity());
    REQUIRE(lod_threshold(chain, 3u) == std::numeric_limits<f32>::infinity());
}
