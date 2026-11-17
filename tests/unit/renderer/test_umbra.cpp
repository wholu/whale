#include "umbra/PagedShadowMap.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <tuple>
#include <vector>

using namespace whale;
using namespace whale::renderer::umbra;

namespace {

// Absolute page coordinates are signed, so pack them through tuples rather than bit fields.
using PageKeyTuple = std::tuple<u32, u32, i32, i32>;

PageKeyTuple key_tuple(const PageKey& key) {
    return {key.clipmap, key.level, key.x, key.y};
}

ShadowCameraView test_camera(Vec3 position = {0.0f, 3.0f, 10.0f}) {
    ShadowCameraView camera;
    camera.position = position;
    camera.forward = normalize(Vec3{0.0f, -0.2f, -1.0f});
    camera.right = normalize(cross(camera.forward, Vec3::unit_y()));
    camera.up = cross(camera.right, camera.forward);
    camera.tan_half_fov_y = std::tan(radians(55.0f) * 0.5f);
    camera.aspect = 16.0f / 9.0f;
    camera.near_plane = 0.1f;
    camera.far_plane = 200.0f;
    return camera;
}

UmbraFrameInput make_input(u64 frame, Vec3 position = {0.0f, 3.0f, 10.0f}) {
    UmbraFrameInput input;
    input.camera = test_camera(position);
    input.light_travel_direction = normalize(Vec3{0.35f, -0.9f, -0.2f});
    input.frame_index = frame;
    return input;
}

UmbraConfig test_config(u32 pages = kDefaultPhysicalPages) {
    UmbraConfig config;
    config.physical_pages = pages;
    config.max_distance = 120.0f;
    return config;
}

} // namespace

TEST_CASE(umbra_config_memory_budget) {
    const UmbraConfig defaults;
    CHECK(defaults.valid());
    CHECK(defaults.level_count() == kNearLevels + kFarLevels);
    CHECK(defaults.atlas_bytes() == 64ull * 1024ull * 1024ull);
    CHECK(defaults.atlas_bytes() <= 256ull * 1024ull * 1024ull);

    UmbraConfig maximum = defaults;
    maximum.physical_pages = kMaxPhysicalPages;
    CHECK(maximum.valid());
    CHECK(maximum.atlas_bytes() == 256ull * 1024ull * 1024ull);

    UmbraConfig invalid = defaults;
    invalid.physical_pages = kMaxPhysicalPages + 1;
    CHECK(!invalid.valid());
    invalid = defaults;
    invalid.pages_per_level_axis = 4;
    CHECK(!invalid.valid());
}

TEST_CASE(umbra_clipmap_extents_and_level_selection) {
    PagedShadowMap atlas;
    const UmbraConfig config = test_config();
    atlas.configure(config);
    const UmbraFramePlan plan = atlas.build_frame(make_input(0));
    CHECK(!plan.pages.empty());

    const std::vector<ClipmapLevel>& levels = atlas.levels();
    REQUIRE(levels.size() == config.level_count());
    CHECK_NEAR(levels[0].extent, 8.0f, 1.0e-4f);
    for (usize index = 1; index < levels.size(); ++index) {
        if (index == kNearLevels) {
            // The far clipmap starts at the near clipmap's coarsest resolution.
            CHECK_NEAR(levels[index].extent, levels[index - 1].extent, 1.0e-3f);
        } else {
            CHECK_NEAR(levels[index].extent, levels[index - 1].extent * 2.0f, 1.0e-3f);
        }
        CHECK_NEAR(levels[index].receiver_distance, levels[index].extent * 0.5f, 1.0e-4f);
    }
    // Near and far clipmaps overlap at one resolution: near level 2 and far level 0 both
    // cover an extent of 32 m, so the clipmap boundary does not change shadow resolution.
    CHECK(levels[kNearLevels].extent == levels[kNearLevels - 1].extent);

    i32 previous = 0;
    for (f32 distance = 0.0f; distance <= config.max_distance; distance += 0.5f) {
        const i32 level = atlas.select_level(distance);
        CHECK(level >= previous);
        CHECK(level >= 0 && static_cast<usize>(level) < levels.size());
        CHECK(distance <= levels[static_cast<usize>(level)].receiver_distance);
        previous = level;
    }
    CHECK(atlas.select_level(0.0f) == 0);
    CHECK(atlas.select_level(1.0e9f) == static_cast<i32>(levels.size()) - 1);

    // Level 1 covers 4..8 m; its blend band is the last 15% of that range.
    const f32 boundary = levels[1].receiver_distance;
    CHECK_NEAR(atlas.level_blend_weight(5.0f), 0.0f, 1.0e-5f);
    CHECK(atlas.level_blend_weight(boundary * 0.95f) > 0.0f);
    CHECK_NEAR(atlas.level_blend_weight(boundary), 1.0f, 1.0e-5f);
    CHECK(atlas.level_blend_weight(4.0f) > 0.0f);
}

TEST_CASE(umbra_page_table_has_no_overlap) {
    PagedShadowMap atlas;
    atlas.configure(test_config(512));
    const UmbraFramePlan plan = atlas.build_frame(make_input(0));
    const std::vector<UmbraPageInfo> pages = atlas.page_infos();
    CHECK(!pages.empty());
    CHECK(pages.size() == plan.stats.resident_pages);

    std::set<PageKeyTuple> keys;
    std::set<u32> slots;
    for (const UmbraPageInfo& page : pages) {
        CHECK(keys.insert(key_tuple(page.key)).second);
        CHECK(slots.insert(page.slot).second);
        CHECK(page.slot < 512);
        const UmbraPageInfo* found = atlas.find_page(page.key);
        REQUIRE(found != nullptr);
        CHECK(found->slot == page.slot);
        REQUIRE(page.key.level < atlas.levels().size());
        const ClipmapLevel& level = atlas.levels()[page.key.level];
        CHECK(level.contains_page(page.key.x, page.key.y));
        const i32 local_x = page.key.x - level.base_page_x;
        const i32 local_y = page.key.y - level.base_page_y;
        CHECK(local_x >= 0 && local_x < static_cast<i32>(kPagesPerLevelAxis));
        CHECK(local_y >= 0 && local_y < static_cast<i32>(kPagesPerLevelAxis));
    }
}

TEST_CASE(umbra_cache_reuse_across_frames) {
    PagedShadowMap atlas;
    const UmbraConfig config = test_config(1024);
    atlas.configure(config);

    const UmbraFramePlan first = atlas.build_frame(make_input(0));
    CHECK(first.stats.hits == 0);
    CHECK(first.stats.rendered > 0);

    const UmbraFramePlan second = atlas.build_frame(make_input(1));
    CHECK(second.stats.rendered == 0);
    CHECK(second.stats.hits == first.stats.requested_pages);
    CHECK(second.stats.misses == 0);
    CHECK_NEAR(second.stats.hit_rate, 1.0f, 1.0e-5f);
    CHECK(second.stats.invalidations == 0);

    // Sub-page camera motion keeps the same page keys (each level snaps to its own page grid).
    const std::vector<UmbraPageInfo> before = atlas.page_infos();
    const UmbraFramePlan shifted = atlas.build_frame(make_input(2, {0.2f, 3.0f, 10.0f}));
    CHECK(shifted.stats.hits > 0);
    CHECK(shifted.stats.invalidations == 0);
    const std::vector<UmbraPageInfo> after = atlas.page_infos();
    REQUIRE(before.size() == after.size());
    for (usize index = 0; index < before.size(); ++index) {
        CHECK(before[index].key == after[index].key);
        CHECK(before[index].slot == after[index].slot);
    }
}

TEST_CASE(umbra_scrolling_pages_are_world_aligned) {
    PagedShadowMap atlas;
    atlas.configure(test_config(1024));
    (void)atlas.build_frame(make_input(0));
    const std::vector<UmbraPageInfo> first = atlas.page_infos();

    // A five metre pan crosses several one-metre near-level pages but stays inside most
    // coarse-level pages. Newly exposed pages must miss; overlapping pages must hit.
    const UmbraFramePlan moved = atlas.build_frame(make_input(1, {5.0f, 3.0f, 10.0f}));
    CHECK(moved.stats.hits > 0);
    CHECK(moved.stats.misses > 0);

    // A page key always denotes the same world cell. Rebuilding at the original position must
    // find the original keys again, not aliased ones from the intermediate frame.
    const UmbraFramePlan returned = atlas.build_frame(make_input(2, {0.0f, 3.0f, 10.0f}));
    CHECK(returned.stats.hits > 0);
    // The intermediate pan is inside the retention window, so the original pages survive and
    // keep their slots. A key that meant one world cell on frame 0 means the same cell here.
    for (const UmbraPageInfo& page : first) {
        const UmbraPageInfo* found = atlas.find_page(page.key);
        REQUIRE(found != nullptr);
        CHECK(found->slot == page.slot);
    }

    // Every rendered page still has a unique key after the scroll.
    std::set<PageKeyTuple> keys;
    for (const UmbraPageDraw& page : moved.pages) {
        CHECK(keys.insert(key_tuple(page.key)).second);
    }
}

TEST_CASE(umbra_page_table_marks_rendered_pages) {
    PagedShadowMap atlas;
    atlas.configure(test_config(1024));
    const UmbraFramePlan first = atlas.build_frame(make_input(0));
    REQUIRE(!first.pages.empty());
    for (const UmbraPageDraw& page : first.pages) {
        REQUIRE(page.level < atlas.levels().size());
        const ClipmapLevel& level = atlas.levels()[page.level];
        const i32 local_x = page.key.x - level.base_page_x;
        const i32 local_y = page.key.y - level.base_page_y;
        REQUIRE(local_x >= 0 && local_x < static_cast<i32>(kPagesPerLevelAxis));
        REQUIRE(local_y >= 0 && local_y < static_cast<i32>(kPagesPerLevelAxis));
        const u32 index = page.level * kPagesPerLevel +
                          static_cast<u32>(local_y) * kPagesPerLevelAxis +
                          static_cast<u32>(local_x);
        const u32 entry = first.table.entries[index];
        CHECK((entry & 0xFFFu) == page.slot);
        CHECK(((entry >> 20u) & 3u) == kPageStateCached);
        CHECK((entry & kPageRenderedThisFrameBit) != 0u);
        CHECK(((entry >> 12u) & 0xFFu) == 255u);
    }

    const UmbraFramePlan second = atlas.build_frame(make_input(1));
    CHECK(second.pages.empty());
    for (const UmbraPageDraw& page : first.pages) {
        const ClipmapLevel& level = atlas.levels()[page.level];
        const i32 local_x = page.key.x - level.base_page_x;
        const i32 local_y = page.key.y - level.base_page_y;
        const u32 index = page.level * kPagesPerLevel +
                          static_cast<u32>(local_y) * kPagesPerLevelAxis +
                          static_cast<u32>(local_x);
        const u32 entry = second.table.entries[index];
        CHECK(((entry >> 20u) & 3u) == kPageStateCached);
        CHECK((entry & kPageRenderedThisFrameBit) == 0u);
    }
}

TEST_CASE(umbra_age_invalidation_and_confidence) {
    UmbraConfig config = test_config(512);
    config.max_age_frames = 4;
    PagedShadowMap atlas;
    atlas.configure(config);

    (void)atlas.build_frame(make_input(0));
    for (u64 frame = 1; frame <= 4; ++frame) {
        const UmbraFramePlan plan = atlas.build_frame(make_input(frame));
        CHECK(plan.stats.rendered == 0);
    }
    const UmbraFramePlan stale = atlas.build_frame(make_input(5));
    CHECK(stale.stats.invalidations > 0);
    CHECK(stale.stats.rendered > 0);
    CHECK(stale.stats.rendered == stale.stats.dirty_pages);
}

TEST_CASE(umbra_moving_object_invalidates_intersecting_pages) {
    PagedShadowMap atlas;
    atlas.configure(test_config(1024));
    (void)atlas.build_frame(make_input(0));

    UmbraFrameInput moved = make_input(1);
    const AABB caster = AABB::from_min_max({-1.0f, 0.0f, 5.0f}, {1.0f, 2.0f, 7.0f});
    moved.moving_bounds = std::span<const AABB>(&caster, 1);
    const UmbraFramePlan plan = atlas.build_frame(moved);
    CHECK(plan.stats.invalidations > 0);
    CHECK(plan.stats.rendered > 0);

    // Every re-rendered page still has a unique key and slot after invalidation.
    std::set<PageKeyTuple> keys;
    for (const UmbraPageDraw& page : plan.pages) {
        CHECK(keys.insert(key_tuple(page.key)).second);
    }

    const UmbraFramePlan clean = atlas.build_frame(make_input(2));
    CHECK(clean.stats.invalidations == 0);
    CHECK(clean.stats.rendered == 0);
}

TEST_CASE(umbra_lru_eviction_is_bounded_and_deterministic) {
    const UmbraConfig config = test_config(64);
    const auto run = [&config](PagedShadowMap& atlas, UmbraFramePlan& second_plan) {
        atlas.configure(config);
        (void)atlas.build_frame(make_input(0));
        second_plan = atlas.build_frame(make_input(1, {-40.0f, 3.0f, -40.0f}));
    };

    PagedShadowMap first;
    UmbraFramePlan first_plan;
    run(first, first_plan);
    CHECK(first.resident_pages() <= 64);
    CHECK(first_plan.stats.evictions > 0);
    CHECK(first_plan.pages.size() <= 64);
    const std::vector<UmbraPageInfo> first_pages = first.page_infos();

    PagedShadowMap second;
    UmbraFramePlan second_plan;
    run(second, second_plan);
    const std::vector<UmbraPageInfo> second_pages = second.page_infos();
    REQUIRE(first_pages.size() == second_pages.size());
    for (usize index = 0; index < first_pages.size(); ++index) {
        CHECK(first_pages[index].key == second_pages[index].key);
        CHECK(first_pages[index].slot == second_pages[index].slot);
    }
    CHECK(first_plan.stats.requested_pages == second_plan.stats.requested_pages);
    CHECK(first_plan.stats.evictions == second_plan.stats.evictions);
}

TEST_CASE(umbra_fallback_selection_parity) {
    const UmbraConfig config = test_config(1024);
    UmbraSupport support;
    support.depth_pages = true;
    support.max_array_layers = 2048;
    support.max_texture_dimension = 4096;

    const char* reason = nullptr;
    CHECK(select_shadow_path(false, config, support, &reason) == ShadowPath::Csm);
    CHECK(reason != nullptr);

    CHECK(select_shadow_path(true, config, support, &reason) == ShadowPath::Umbra);

    UmbraSupport too_few_layers = support;
    too_few_layers.max_array_layers = 256;
    CHECK(select_shadow_path(true, config, too_few_layers, &reason) == ShadowPath::Csm);
    CHECK(reason != nullptr);

    UmbraSupport no_depth_pages = support;
    no_depth_pages.depth_pages = false;
    CHECK(select_shadow_path(true, config, no_depth_pages, &reason) == ShadowPath::Csm);

    UmbraConfig invalid = config;
    invalid.physical_pages = 0;
    CHECK(select_shadow_path(true, invalid, support, &reason) == ShadowPath::Csm);

    // A fallback plan allocates no pages and leaves the CSM path untouched.
    PagedShadowMap unconfigured;
    const UmbraFramePlan plan = unconfigured.build_frame(make_input(0));
    CHECK(plan.pages.empty());
    CHECK(plan.stats.requested_pages == 0);
    CHECK(plan.stats.resident_pages == 0);
}

TEST_CASE(umbra_frame_plan_is_deterministic) {
    PagedShadowMap atlas;
    atlas.configure(test_config(512));
    (void)atlas.build_frame(make_input(2));
    // Force a full re-render on both plans so the page lists are non-empty and comparable.
    UmbraFrameInput first_input = make_input(3);
    first_input.light_changed = true;
    UmbraFrameInput second_input = make_input(4);
    second_input.light_changed = true;
    const UmbraFramePlan first = atlas.build_frame(first_input);
    const UmbraFramePlan second = atlas.build_frame(second_input);

    CHECK(!first.pages.empty());
    REQUIRE(first.pages.size() == second.pages.size());
    for (usize index = 0; index < first.pages.size(); ++index) {
        CHECK(first.pages[index].key == second.pages[index].key);
        CHECK(first.pages[index].slot == second.pages[index].slot);
        CHECK(first.pages[index].level == second.pages[index].level);
        for (u32 element = 0; element < 16; ++element) {
            CHECK_NEAR(first.pages[index].view_proj.m[element],
                       second.pages[index].view_proj.m[element], 1.0e-6f);
        }
    }
    CHECK(first.gpu.params.x == second.gpu.params.x);
    for (u32 level = 0; level < static_cast<u32>(first.gpu.params.x); ++level) {
        CHECK_NEAR(first.gpu.levels[level].grid.x, second.gpu.levels[level].grid.x, 1.0e-6f);
        CHECK_NEAR(first.gpu.levels[level].grid.w, second.gpu.levels[level].grid.w, 1.0e-6f);
    }
}

TEST_CASE(umbra_depth_epoch_change_invalidates_cache) {
    PagedShadowMap atlas;
    atlas.configure(test_config(1024));
    (void)atlas.build_frame(make_input(0));
    const f32 first_origin = atlas.levels().front().depth_origin;

    // The light travels mostly toward -Z, so moving far down Z changes the quantized
    // light-space depth origin and must invalidate every cached page.
    const UmbraFramePlan moved = atlas.build_frame(make_input(1, {0.0f, 3.0f, 500.0f}));
    const f32 second_origin = atlas.levels().front().depth_origin;
    CHECK(std::fabs(second_origin - first_origin) >= 30.0f);
    CHECK(moved.stats.invalidations > 0);
    CHECK(moved.stats.rendered > 0);
}

TEST_CASE(umbra_light_change_invalidates_every_page) {
    PagedShadowMap atlas;
    atlas.configure(test_config(512));
    (void)atlas.build_frame(make_input(0));
    const u32 resident_before = atlas.resident_pages();
    REQUIRE(resident_before > 0);

    UmbraFrameInput changed = make_input(1);
    changed.light_changed = true;
    changed.light_travel_direction = normalize(Vec3{-0.4f, -0.8f, 0.1f});
    const UmbraFramePlan plan = atlas.build_frame(changed);
    CHECK(plan.stats.invalidations == resident_before);
    CHECK(plan.stats.rendered > 0);

    // Page keys belong to the new clipmap frames, and the old cache entries were replaced.
    for (const UmbraPageDraw& page : plan.pages) {
        CHECK(page.key.level < atlas.levels().size());
    }
}
