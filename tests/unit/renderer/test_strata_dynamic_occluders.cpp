// Gates for the dynamic-occluder mask (lane C.5a). Device free: these rects are exactly the tiles
// strata_hzb_build.comp stamps as incomplete, so a wrong rect either hides a visible cluster or leaves a
// stale occluder in place.

#include "strata/StrataDynamicOccluders.h"
#include "test_framework.h"

#include <cmath>
#include <limits>
#include <vector>

namespace {

using whale::AABB;
using whale::f32;
using whale::Mat4;
using whale::u32;
using whale::Vec3;
using namespace whale::renderer::strata;

// A camera at the origin looking down -Z, matching the engine's right-handed [0, 1] depth convention.
[[nodiscard]] Mat4 ortho_camera() {
    return Mat4::ortho_rh_zo(-10.0f, 10.0f, -10.0f, 10.0f, 0.1f, 100.0f);
}

[[nodiscard]] AABB box(const Vec3& center, f32 half_extent) {
    return AABB::from_center_extents(center, Vec3{half_extent, half_extent, half_extent});
}

} // namespace

TEST_CASE(dynamic_rect_covers_the_projected_tile_range) {
    // A one-unit cube dead centre of a 64 x 64 mip 0 covers the middle tiles, not the whole grid.
    const AABB centre = box(Vec3{0.0f, 0.0f, -10.0f}, 1.0f);
    StrataDynamicRect rect;
    REQUIRE(strata_dynamic_rect_from_bounds(centre, ortho_camera(), 64u, 64u, rect));
    // NDC of +/-1 unit at depth 10 under this ortho: x in [-0.1, 0.1] -> pixels [28.8, 35.2].
    CHECK(rect.x0 == 28u);
    CHECK(rect.x1 == 36u);
    CHECK(rect.y0 == 28u);
    CHECK(rect.y1 == 36u);
    CHECK(rect.x0 <= rect.x1);
    CHECK(rect.y0 <= rect.y1);
    // Deep in the corner the rect lands in the top-left tiles, and the y flip is applied: the +Y side of
    // the world is the TOP row, which is the small row index.
    const AABB corner = box(Vec3{-8.0f, 8.0f, -10.0f}, 0.5f);
    REQUIRE(strata_dynamic_rect_from_bounds(corner, ortho_camera(), 64u, 64u, rect));
    CHECK(rect.x0 < 16u);
    CHECK(rect.y0 < 16u);
    // The symmetric corner is on the opposite side of both axes.
    const AABB opposite = box(Vec3{8.0f, -8.0f, -10.0f}, 0.5f);
    REQUIRE(strata_dynamic_rect_from_bounds(opposite, ortho_camera(), 64u, 64u, rect));
    CHECK(rect.x0 > 48u);
    CHECK(rect.y0 > 48u);
}

TEST_CASE(dynamic_rect_rejects_what_it_cannot_project) {
    StrataDynamicRect rect;
    const Mat4 camera = ortho_camera();
    // Behind the eye: every corner has w <= 0.
    CHECK(!strata_dynamic_rect_from_bounds(box(Vec3{0.0f, 0.0f, 10.0f}, 1.0f), camera, 64u, 64u, rect));
    // Fully outside the ortho box.
    CHECK(!strata_dynamic_rect_from_bounds(box(Vec3{40.0f, 0.0f, -10.0f}, 1.0f), camera, 64u, 64u, rect));
    CHECK(!strata_dynamic_rect_from_bounds(box(Vec3{0.0f, 0.0f, -500.0f}, 1.0f), camera, 64u, 64u, rect));
    // Degenerate inputs never produce a rect: an invalid AABB, a zero extent, a non-finite corner.
    CHECK(!strata_dynamic_rect_from_bounds(AABB{}, camera, 64u, 64u, rect));
    CHECK(!strata_dynamic_rect_from_bounds(box(Vec3{0.0f, 0.0f, -10.0f}, 1.0f), camera, 0u, 64u, rect));
    CHECK(!strata_dynamic_rect_from_bounds(box(Vec3{0.0f, 0.0f, -10.0f}, 1.0f), camera, 64u, 0u, rect));
    AABB broken = box(Vec3{0.0f, 0.0f, -10.0f}, 1.0f);
    broken.max.x = std::numeric_limits<f32>::quiet_NaN();
    CHECK(!strata_dynamic_rect_from_bounds(broken, camera, 64u, 64u, rect));
}

TEST_CASE(dynamic_rect_clamps_a_partially_visible_box) {
    // A box straddling the left edge must clamp to column 0 rather than wrapping around, because the
    // shader compares unsigned tile coordinates.
    const Mat4 camera = ortho_camera();
    StrataDynamicRect rect;
    REQUIRE(strata_dynamic_rect_from_bounds(box(Vec3{-9.5f, 0.0f, -10.0f}, 2.0f), camera, 64u, 64u,
                                           rect));
    CHECK(rect.x0 == 0u);
    CHECK(rect.x1 < 64u);
    // A box covering the whole view covers every tile exactly once.
    REQUIRE(strata_dynamic_rect_from_bounds(AABB::from_min_max(Vec3{-20.0f, -20.0f, -50.0f},
                                                               Vec3{20.0f, 20.0f, -1.0f}),
                                            camera, 32u, 32u, rect));
    CHECK(rect.x0 == 0u);
    CHECK(rect.y0 == 0u);
    CHECK(rect.x1 == 31u);
    CHECK(rect.y1 == 31u);
}

TEST_CASE(dynamic_rects_deduplicate_and_cap) {
    const Mat4 camera = ortho_camera();
    std::vector<AABB> boxes;
    // Two items inside one tile: one rect, not two.
    boxes.push_back(box(Vec3{0.0f, 0.0f, -10.0f}, 0.05f));
    boxes.push_back(box(Vec3{0.01f, 0.01f, -10.0f}, 0.05f));
    // One item that cannot be projected, which must not consume a slot.
    boxes.push_back(box(Vec3{0.0f, 0.0f, 10.0f}, 1.0f));
    std::vector<StrataDynamicRect> rects;
    CHECK(strata_dynamic_rects(boxes, camera, 64u, 64u, rects) == 1u);
    // Distinct items are kept apart.
    boxes.push_back(box(Vec3{5.0f, 0.0f, -10.0f}, 0.5f));
    CHECK(strata_dynamic_rects(boxes, camera, 64u, 64u, rects) == 2u);
    // The cap holds: more boxes than slots yields exactly the cap, in input order.
    std::vector<AABB> many;
    for (u32 index = 0; index < kStrataMaxDynamicRects + 20u; ++index) {
        const f32 x = -9.0f + static_cast<f32>(index) * 0.25f;
        many.push_back(box(Vec3{x, 0.0f, -10.0f}, 0.05f));
    }
    const u32 capped = strata_dynamic_rects(many, camera, 256u, 64u, rects);
    CHECK(capped <= kStrataMaxDynamicRects);
    CHECK(capped == rects.size());
    // Determinism: the same input produces the same rects in the same order.
    std::vector<StrataDynamicRect> again;
    const u32 repeated = strata_dynamic_rects(many, camera, 256u, 64u, again);
    CHECK(repeated == capped);
    for (u32 index = 0; index < capped; ++index) {
        CHECK(again[index].x0 == rects[index].x0);
        CHECK(again[index].x1 == rects[index].x1);
    }
    // Empty input is not an error.
    CHECK(strata_dynamic_rects({}, camera, 64u, 64u, rects) == 0u);
}

TEST_CASE(dynamic_mask_packing_clears_the_tail) {
    std::vector<StrataDynamicRect> rects{{1u, 2u, 3u, 4u}, {5u, 6u, 7u, 8u}};
    std::vector<u32> mask(strata_dynamic_mask_bytes(4u) / 4u, 0xFFFFFFFFu);
    CHECK(strata_write_dynamic_mask(rects, mask) == 2u);
    CHECK(mask[0] == 2u);
    CHECK(mask[4] == 1u);
    CHECK(mask[5] == 2u);
    CHECK(mask[6] == 3u);
    CHECK(mask[7] == 4u);
    CHECK(mask[8] == 5u);
    CHECK(mask[11] == 8u);
    // Unused entries are zeroed, so a frame with fewer rects cannot inherit the previous tail.
    CHECK(mask[12] == 0u);
    CHECK(mask[15] == 0u);
    // Fewer rects on the next frame clears the ones that are gone.
    CHECK(strata_write_dynamic_mask(std::span<const StrataDynamicRect>(rects.data(), 1u), mask) == 1u);
    CHECK(mask[0] == 1u);
    CHECK(mask[8] == 0u);
    CHECK(mask[11] == 0u);
    // An empty list is the disabled mask: count 0 and every entry zero.
    CHECK(strata_write_dynamic_mask({}, mask) == 0u);
    CHECK(mask[0] == 0u);
    CHECK(mask[4] == 0u);
    // A destination without room for a header reports zero instead of writing out of bounds.
    std::vector<u32> tiny(2u, 7u);
    CHECK(strata_write_dynamic_mask(rects, tiny) == 0u);
    // The capacity is bounded by the destination, not by the input.
    std::vector<u32> one_slot(strata_dynamic_mask_bytes(1u) / 4u, 0u);
    CHECK(strata_write_dynamic_mask(rects, one_slot) == 1u);
    CHECK(one_slot[0] == 1u);
}
