// test_hiz_occlusion.cpp - lane E2: the hierarchical-Z decision the scene culler makes.
//
// These gates are about conservatism, not about occlusion rate. A wrong "occluded" hides geometry that
// the player can see, so every gate that exercises an ambiguous case asserts PossiblyVisible. The two
// positive gates assert Occluded because skipping there is the entire point of the feature.

#include "cull/HizOcclusion.h"
#include "test_framework.h"

#include <vector>

using namespace whale;
using namespace whale::renderer::cull;

namespace {

// One level-0 mip of 4x4 texels covering the whole depth range at `depth`, plus a flat level-1 of 2x2.
struct MiniPyramid {
    std::vector<f32> level0;
    std::vector<f32> level1;
    HizMipView mips[2]{};
    HizPyramidView view{};

    explicit MiniPyramid(f32 surface, bool empty = false) {
        level0.assign(4u * 4u * 2u, 0.0f);
        level1.assign(2u * 2u * 2u, 0.0f);
        // `farthest == 0` is the "nothing rendered here" marker, so an empty pyramid writes zero into
        // the farthest lane of every texel.
        const f32 farthest = empty ? 0.0f : surface;
        for (u32 texel = 0; texel < 16u; ++texel) {
            level0[texel * 2u] = surface;
            level0[texel * 2u + 1u] = farthest;
        }
        for (u32 texel = 0; texel < 4u; ++texel) {
            level1[texel * 2u] = surface;
            level1[texel * 2u + 1u] = farthest;
        }
        mips[0] = HizMipView{level0.data(), 4u, 4u};
        mips[1] = HizMipView{level1.data(), 2u, 2u};
        view = HizPyramidView{mips, 2u};
    }
};

Mat4 ortho_view() {
    // Right-handed orthographic eye looking down -Z: a box in front of the camera keeps w == 1 for
    // every corner, which is the case where "behind the eye" only shows up in depth.
    return Mat4::ortho_rh_zo(-1.0f, 1.0f, -1.0f, 1.0f, 0.1f, 100.0f);
}

} // namespace

TEST_CASE(hiz_rect_is_occluded_when_every_texel_is_nearer) {
    MiniPyramid pyramid(0.25f);
    const HizTexelRect rect{0u, 0u, 4u, 4u};
    CHECK(hiz_rect_occluded(pyramid.view, rect, 0.75f, 0.9f) == HizResult::Occluded);
    // A box that starts nearer than the surfaces cannot be hidden by them.
    CHECK(hiz_rect_occluded(pyramid.view, rect, 0.10f, 0.20f) == HizResult::PossiblyVisible);
}

TEST_CASE(hiz_empty_texels_never_occlude) {
    // `farthest == 0` marks a texel nothing was rendered into (sky). Treating it as "far" would hide
    // every box that projects onto the sky.
    MiniPyramid pyramid(0.25f, true);
    const HizTexelRect rect{0u, 0u, 4u, 4u};
    CHECK(hiz_rect_occluded(pyramid.view, rect, 0.75f, 0.9f) == HizResult::PossiblyVisible);
}

TEST_CASE(hiz_partial_coverage_is_possibly_visible) {
    // A rectangle that only partly covers nearer geometry must not be culled: the uncovered part may
    // show the box. The walker descends a level instead of answering from the coarse texel.
    MiniPyramid pyramid(0.25f);
    // Break one coarse texel at level 1 by making its four level-0 texels far, so the descent finds it.
    for (u32 texel = 0; texel < 4u; ++texel) {
        pyramid.level0[texel * 2u + 1u] = 0.95f;
        pyramid.level0[texel * 2u] = 0.90f;
    }
    pyramid.level1[0 * 2u] = 0.90f;
    pyramid.level1[0 * 2u + 1u] = 0.95f;
    const HizTexelRect rect{0u, 0u, 4u, 4u};
    CHECK(hiz_rect_occluded(pyramid.view, rect, 0.75f, 0.9f) == HizResult::PossiblyVisible);
}

TEST_CASE(hiz_projection_is_conservative_at_the_edges) {
    const Mat4 view_projection = ortho_view();
    // A box filling the view maps to the whole 8x8 target.
    HizTexelRect rect;
    f32 nearest = 0.0f;
    f32 farthest = 0.0f;
    const AABB whole = AABB::from_min_max({-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f});
    REQUIRE(hiz_project_bounds(view_projection, whole, 8u, 8u, 0u, rect, &nearest, &farthest));
    CHECK(rect.x0 == 0u);
    CHECK(rect.y0 == 0u);
    CHECK(rect.x1 == 8u);
    CHECK(rect.y1 == 8u);
    // Depths are normalised into [0, 1] whatever the orientation of the box in view space, and the
    // nearest corner is never farther than the farthest one.
    CHECK(nearest >= 0.0f);
    CHECK(nearest <= 1.0f);
    CHECK(farthest >= 0.0f);
    CHECK(farthest <= 1.0f);
    CHECK(nearest <= farthest);

    // Padding grows the rectangle outwards, which is what keeps the test pessimistic.
    HizTexelRect padded;
    const AABB small = AABB::from_min_max({-0.1f, -0.1f, -0.1f}, {0.1f, 0.1f, 0.1f});
    REQUIRE(hiz_project_bounds(view_projection, small, 8u, 8u, 0u, rect));
    REQUIRE(hiz_project_bounds(view_projection, small, 8u, 8u, 2u, padded));
    CHECK(padded.x0 < rect.x0);
    CHECK(padded.y1 > rect.y1);
}

TEST_CASE(hiz_projection_rejects_what_it_cannot_test) {
    const Mat4 view_projection = ortho_view();
    HizTexelRect rect;
    // Behind the eye: every corner has w == 1 under an orthographic projection, so the rejection has
    // to come from the depth range, not from w.
    const AABB behind = AABB::from_min_max({-0.5f, -0.5f, 50.0f}, {0.5f, 0.5f, 60.0f});
    CHECK(!hiz_project_bounds(view_projection, behind, 8u, 8u, 0u, rect));

    // Off screen to the right.
    const AABB outside = AABB::from_min_max({20.0f, -0.5f, -1.0f}, {21.0f, 0.5f, 0.0f});
    CHECK(!hiz_project_bounds(view_projection, outside, 8u, 8u, 0u, rect));

    // A degenerate box is an authoring error, not something to cull.
    const AABB degenerate = AABB::from_min_max({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f});
    CHECK(!hiz_project_bounds(view_projection, degenerate, 8u, 8u, 0u, rect));

    // And a zero-sized target has nothing to test against.
    CHECK(!hiz_project_bounds(view_projection, AABB::from_min_max({-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}),
                              0u, 8u, 0u, rect));
}

TEST_CASE(hiz_test_bounds_combines_projection_and_walk) {
    MiniPyramid pyramid(0.25f);
    const Mat4 view_projection = ortho_view();
    // The combined test must agree with its two halves: it is Occluded exactly when the box's nearest
    // point is farther than the depth stored in the pyramid (0.25).
    const AABB hidden = AABB::from_min_max({-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, -0.5f});
    HizTexelRect rect;
    f32 nearest = 0.0f;
    f32 farthest = 0.0f;
    REQUIRE(hiz_project_bounds(view_projection, hidden, 4u, 4u, 0u, rect, &nearest, &farthest));
    const HizResult combined = hiz_test_bounds(view_projection, hidden, pyramid.view, 0u, nullptr);
    CHECK(combined == (0.25f < nearest ? HizResult::Occluded : HizResult::PossiblyVisible));
    CHECK(hiz_rect_occluded(pyramid.view, rect, nearest, farthest) == combined);

    // Because the projection rejects anything at or behind the eye, such a box is reported visible
    // rather than "occluded by the sky".
    const AABB behind = AABB::from_min_max({-1.0f, -1.0f, 50.0f}, {1.0f, 1.0f, 60.0f});
    CHECK(hiz_test_bounds(view_projection, behind, pyramid.view, 0u, nullptr) ==
          HizResult::PossiblyVisible);
}
