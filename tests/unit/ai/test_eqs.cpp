#include "ai_test_helpers.h"
#include "whale/ai/Eqs.h"
#include "test_framework.h"

#include <cmath>
#include <cstdint>
#include <string>

namespace {

using namespace whale;
using namespace whale::ai;

EqsContext make_context(const Vec3& location = Vec3{}) {
    EqsContext context;
    context.location = location;
    context.forward = Vec3{0.0f, 0.0f, -1.0f};
    return context;
}

} // namespace

TEST_CASE(ai_eqs_distance_scores_nearest_first) {
    EqsQuery query;
    query.generator = make_grid_generator(Vec3{0.0f, 0.0f, 0.0f}, Vec3{4.0f, 0.0f, 4.0f}, 2.0f);
    query.tests.push_back(make_distance_test(10.0f));
    query.best_n = 3;

    const EqsContext context = make_context();
    const EqsResult result = run_eqs(query, context);

    REQUIRE(result.items.size() == 3);
    CHECK(result.truncated);
    CHECK(result.generated == 25);
    CHECK(result.passed == 25);
    CHECK_NEAR(result.items[0].location.x, 0.0f, 1.0e-5f);
    CHECK_NEAR(result.items[0].location.z, 0.0f, 1.0e-5f);
    CHECK_NEAR(result.items[0].score, 1.0f, 1.0e-5f);
    for (usize index = 1; index < result.items.size(); ++index) {
        CHECK(result.items[index - 1].score >= result.items[index].score);
    }
}

TEST_CASE(ai_eqs_ties_break_by_generation_index) {
    EqsQuery query;
    query.generator = make_ring_generator(Vec3{0.0f, 0.0f, 0.0f}, 5.0f, 4);
    query.tests.push_back(make_distance_test(10.0f));
    query.best_n = 2;

    const EqsContext context = make_context();
    const EqsResult result = run_eqs(query, context);

    REQUIRE(result.items.size() == 2);
    CHECK(result.items[0].index == 0);
    CHECK(result.items[1].index == 1);
    CHECK_NEAR(result.items[0].score, result.items[1].score, 1.0e-6f);
}

TEST_CASE(ai_eqs_dot_prefers_points_in_front) {
    EqsQuery query;
    query.generator = make_ring_generator(Vec3{0.0f, 0.0f, 0.0f}, 5.0f, 4);
    query.tests.push_back(make_dot_test(Vec3{0.0f, 0.0f, -1.0f}));
    query.best_n = 4;

    const EqsContext context = make_context();
    const EqsResult result = run_eqs(query, context);

    REQUIRE(result.items.size() == 4);
    CHECK_NEAR(result.items[0].location.z, -5.0f, 1.0e-5f);
    CHECK_NEAR(result.items[0].score, 1.0f, 1.0e-5f);
    CHECK_NEAR(result.items[1].score, 0.5f, 1.0e-5f);
 // The +Z point points away from the -Z reference and scores zero.
    CHECK_NEAR(result.items[3].score, 0.0f, 1.0e-5f);
}

TEST_CASE(ai_eqs_scoring_uses_weights) {
    EqsQuery query;
    query.generator = make_ring_generator(Vec3{0.0f, 0.0f, 0.0f}, 5.0f, 4);
    query.tests.push_back(make_distance_test(10.0f, 1.0f));
    query.tests.push_back(make_dot_test(Vec3{0.0f, 0.0f, -1.0f}, 3.0f));
    query.best_n = 4;

    const EqsContext context = make_context();
    const EqsResult result = run_eqs(query, context);

    REQUIRE(result.items.size() == 4);
    CHECK_NEAR(result.items[0].location.z, -5.0f, 1.0e-5f);
    CHECK_NEAR(result.items[0].score, 0.875f, 1.0e-5f);
    CHECK_NEAR(result.items[1].score, 0.5f, 1.0e-5f);
    CHECK_NEAR(result.items[0].test_scores[0], 0.5f, 1.0e-5f);
    CHECK_NEAR(result.items[0].test_scores[1], 1.0f, 1.0e-5f);
}

TEST_CASE(ai_eqs_visibility_filters_blocked_candidates) {
    EqsQuery query;
    query.generator = make_ring_generator(Vec3{0.0f, 0.0f, 0.0f}, 5.0f, 8);
    EqsTest test = make_visibility_test();
    test.require_visible = true;
    query.tests.push_back(test);
    query.best_n = 0;

    EqsContext context = make_context();
 // Only the back-left arc is visible. The -0.5 threshold keeps the
 // near-zero X points away from a sign-of-zero edge case.
    context.visible = [](const Vec3&, const Vec3& to) { return to.x < -0.5f; };
    const EqsResult result = run_eqs(query, context);

    CHECK(result.generated == 8);
    CHECK(result.filtered == 5);
    REQUIRE(result.items.size() == 3);
    for (const EqsItem& item : result.items) {
        CHECK(item.location.x < -0.5f);
        CHECK_NEAR(item.score, 1.0f, 1.0e-5f);
    }
}

TEST_CASE(ai_eqs_path_distance_uses_navmesh) {
    const navigation::NavMesh navmesh = ai_test::build_ground_navmesh(20.0f);
    REQUIRE(navmesh.valid());

    EqsQuery query;
    query.generator = make_grid_generator(Vec3{0.0f, 0.0f, 0.0f}, Vec3{4.0f, 0.0f, 4.0f}, 2.0f);
    query.tests.push_back(make_path_distance_test(10.0f));
    query.best_n = 4;

    EqsContext context = make_context();
    context.navmesh = &navmesh;
    const EqsResult result = run_eqs(query, context);

    REQUIRE(result.items.size() == 4);
    CHECK_NEAR(result.items[0].location.x, 0.0f, 1.0e-5f);
    CHECK_NEAR(result.items[0].location.z, 0.0f, 1.0e-5f);
 // Detour projects onto the cell-aligned navmesh, so the zero-length
 // request can still report a short path.
    CHECK(result.items[0].score >= 0.95f);
    for (usize index = 1; index < result.items.size(); ++index) {
        CHECK(result.items[index - 1].score >= result.items[index].score);
    }

 // Without a navmesh the test cannot evaluate and removes every candidate.
    EqsContext no_nav = make_context();
    const EqsResult unavailable = run_eqs(query, no_nav);
    CHECK(unavailable.items.empty());
    CHECK(unavailable.filtered == unavailable.generated);
}

TEST_CASE(ai_eqs_nav_random_is_deterministic) {
    const navigation::NavMesh navmesh = ai_test::build_ground_navmesh(20.0f);
    REQUIRE(navmesh.valid());

    EqsQuery query;
    query.generator = make_nav_random_generator(Vec3{0.0f, 0.0f, 0.0f}, 8, 0.0f, 12345u);
    query.tests.push_back(make_distance_test(10.0f));
    query.best_n = 0;

    EqsContext first_context = make_context();
    first_context.navmesh = &navmesh;
    EqsContext second_context = make_context();
    second_context.navmesh = &navmesh;

    const EqsResult first = run_eqs(query, first_context);
    const EqsResult second = run_eqs(query, second_context);

    REQUIRE(first.items.size() == 8);
    REQUIRE(second.items.size() == first.items.size());
    for (usize index = 0; index < first.items.size(); ++index) {
        CHECK_NEAR(first.items[index].location.x, second.items[index].location.x, 1.0e-6f);
        CHECK_NEAR(first.items[index].location.y, second.items[index].location.y, 1.0e-6f);
        CHECK_NEAR(first.items[index].location.z, second.items[index].location.z, 1.0e-6f);
        CHECK_NEAR(first.items[index].score, second.items[index].score, 1.0e-6f);
    }
}

TEST_CASE(ai_eqs_grid_projects_onto_navmesh) {
    const navigation::NavMesh navmesh = ai_test::build_ground_navmesh(20.0f);
    REQUIRE(navmesh.valid());

    EqsQuery query;
    query.generator = make_grid_generator(Vec3{0.0f, 0.5f, 0.0f}, Vec3{2.0f, 0.0f, 2.0f}, 2.0f);
    query.generator.project_to_nav = true;
    query.tests.push_back(make_distance_test(10.0f));
    query.best_n = 0;

    EqsContext context = make_context();
    context.navmesh = &navmesh;
    const EqsResult result = run_eqs(query, context);

    REQUIRE(result.items.size() == 9);
    for (const EqsItem& item : result.items) {
 // Recast quantizes the walkable surface to its cell height.
        CHECK(item.location.y >= -0.1f);
        CHECK(item.location.y < 0.3f);
    }
}



// depth, produces the same item KIND. A projected grid is a Nav item (every point of
// it is on the navmesh) and an unprojected one is a Plane item (it may lie off the
// mesh), so the two cannot be composed without handing the caller mixed guarantees.
TEST_CASE(ai_eqs_composite_flattens_matching_children_in_order) {
    const navigation::NavMesh navmesh = ai_test::build_ground_navmesh(20.0f);
    REQUIRE(navmesh.valid());

    Array<EqsGenerator> children;
    EqsGenerator near = make_grid_generator(Vec3{-2.0f, 0.0f, 0.0f}, Vec3{1.0f, 0.0f, 1.0f}, 1.0f);
    near.project_to_nav = true;
    children.push_back(near);
    EqsGenerator far = make_grid_generator(Vec3{2.0f, 0.0f, 0.0f}, Vec3{1.0f, 0.0f, 1.0f}, 1.0f);
    far.project_to_nav = true;
    children.push_back(far);

    EqsQuery query;
    query.generator = make_composite_generator(std::move(children));
    query.tests.push_back(make_distance_test(20.0f));
    query.best_n = 0;

    EqsContext context = make_context();
    context.navmesh = &navmesh;
    const EqsResult result = run_eqs(query, context);

 // Two 3x3 grids, flattened child by child: 9 + 9 items. The output is sorted by
 // score, so the generation indices are a set rather than a sequence, but they
 // still cover the flattening order exactly once each - which is what makes a
 // tie between two items from different children deterministic.
    REQUIRE(result.generated == 18);
    CHECK(result.composite_mismatches == 0);
    CHECK(result.items.size() == 18);
    u32 index_sum = 0;
    for (const EqsItem& item : result.items) {
        index_sum += item.index;
        CHECK(item.kind == EqsItemKind::Nav);
    }
    CHECK(index_sum == 17u * 18u / 2u);
 // The first child's items all come before the second child's, so the composite
 // order is observable: the nearest item overall is in the first child.
    CHECK(result.items[0].location.x < 0.0f);
}

TEST_CASE(ai_eqs_composite_mismatched_kinds_generate_nothing) {
    const navigation::NavMesh navmesh = ai_test::build_ground_navmesh(20.0f);
    REQUIRE(navmesh.valid());

    Array<EqsGenerator> children;
    children.push_back(make_grid_generator(Vec3{0.0f, 0.0f, 0.0f}, Vec3{2.0f, 0.0f, 2.0f}, 2.0f));
    children.push_back(make_nav_random_generator(Vec3{0.0f, 0.0f, 0.0f}, 4, 0.0f, 7u));

    EqsQuery query;
    query.generator = make_composite_generator(std::move(children));
    query.tests.push_back(make_distance_test(10.0f));
    query.best_n = 0;

    EqsContext context = make_context();
    context.navmesh = &navmesh;
    const EqsResult result = run_eqs(query, context);

 // A Plane grid beside a Nav generator: no items at all, and the count says so.
 // That count is what separates "the query is malformed" from "the world is
 // empty" - the reference's EQS editor reports the same mismatch on the option.
    CHECK(result.generated == 0);
    CHECK(result.items.empty());
    CHECK(result.composite_mismatches == 1);
    CHECK(result.filtered == 0);
 // The inspection path agrees, so a tool and the query can never disagree.
    const EqsCompositeReport report = eqs_inspect_composite(query.generator);
    CHECK(!report.flattened);
    CHECK(report.mismatch_count == 1);
    CHECK(report.composite_count == 1);
    REQUIRE(report.child_kinds.size() == 2);
    CHECK(report.child_kinds[0] == EqsItemKind::Plane);
    CHECK(report.child_kinds[1] == EqsItemKind::Nav);
}

TEST_CASE(ai_eqs_composite_nested_mismatch_stops_the_outer_one) {
    const navigation::NavMesh navmesh = ai_test::build_ground_navmesh(20.0f);
    REQUIRE(navmesh.valid());

 // Inner: two matching nav generators, so it flattens on its own.
    Array<EqsGenerator> inner_children;
    EqsGenerator inner_grid = make_grid_generator(Vec3{0.0f, 0.0f, 0.0f}, Vec3{1.0f, 0.0f, 1.0f}, 1.0f);
    inner_grid.project_to_nav = true;
    inner_children.push_back(inner_grid);
    inner_children.push_back(make_nav_random_generator(Vec3{0.0f, 0.0f, 0.0f}, 2, 0.0f, 3u));
    const EqsGenerator inner = make_composite_generator(std::move(inner_children));
    CHECK(eqs_composite_is_flattened(inner));

 // Outer: the matching inner composite beside a plane grid, so the OUTER one
 // mismatches even though the inner one is fine.
    Array<EqsGenerator> outer_children;
    outer_children.push_back(inner);
    outer_children.push_back(make_grid_generator(Vec3{4.0f, 0.0f, 0.0f}, Vec3{1.0f, 0.0f, 1.0f}, 1.0f));
    EqsQuery query;
    query.generator = make_composite_generator(std::move(outer_children));
    query.tests.push_back(make_distance_test(10.0f));

    EqsContext context = make_context();
    context.navmesh = &navmesh;
    const EqsResult result = run_eqs(query, context);

    CHECK(result.generated == 0);
    CHECK(result.composite_mismatches == 1); // only the outer one is malformed
    const EqsCompositeReport report = eqs_inspect_composite(query.generator);
    CHECK(!report.flattened);
    CHECK(report.composite_count == 2);
    CHECK(report.mismatch_count == 1);
    REQUIRE(report.child_kinds.size() == 2);
    CHECK(report.child_kinds[0] == EqsItemKind::Nav);  // the inner composite's kind
    CHECK(report.child_kinds[1] == EqsItemKind::Plane);

 // And an inner mismatch also stops the outer one, which is the nested-first
 // order: the inner is verified before its enclosing composite.
    Array<EqsGenerator> bad_inner_children;
    bad_inner_children.push_back(make_grid_generator(Vec3{0.0f, 0.0f, 0.0f}, Vec3{1.0f, 0.0f, 1.0f}, 1.0f));
    bad_inner_children.push_back(make_nav_random_generator(Vec3{0.0f, 0.0f, 0.0f}, 2, 0.0f, 5u));
    const EqsGenerator bad_inner = make_composite_generator(std::move(bad_inner_children));
    CHECK(!eqs_composite_is_flattened(bad_inner));

    Array<EqsGenerator> mixed_children;
    mixed_children.push_back(bad_inner);
    mixed_children.push_back(make_grid_generator(Vec3{4.0f, 0.0f, 0.0f}, Vec3{1.0f, 0.0f, 1.0f}, 1.0f));
    EqsQuery mixed_query;
    mixed_query.generator = make_composite_generator(std::move(mixed_children));
    mixed_query.tests.push_back(make_distance_test(10.0f));
    const EqsResult mixed = run_eqs(mixed_query, context);
    CHECK(mixed.generated == 0);
 // Generation reports the composite that actually refused to flatten - the outer
 // one, whose own check runs and bails. Two views of the same defect, on purpose:
 // the query tells the caller what stopped it, the inspector tells an author
 // every depth that is malformed.
    CHECK(mixed.composite_mismatches == 1);
    const EqsCompositeReport mixed_report = eqs_inspect_composite(mixed_query.generator);
    CHECK(mixed_report.composite_count == 2);
    CHECK(mixed_report.mismatch_count == 2); // the inner one and its parent
}

TEST_CASE(ai_eqs_composite_kind_flows_into_the_tests) {
    const navigation::NavMesh navmesh = ai_test::build_ground_navmesh(20.0f);
    REQUIRE(navmesh.valid());

 // A composite of nav children, so the path test can evaluate every item.
    Array<EqsGenerator> children;
    EqsGenerator grid = make_grid_generator(Vec3{0.0f, 0.5f, 0.0f}, Vec3{2.0f, 0.0f, 2.0f}, 2.0f);
    grid.project_to_nav = true;
    children.push_back(grid);
    EqsGenerator ring = make_ring_generator(Vec3{0.0f, 0.5f, 0.0f}, 2.0f, 4);
    ring.project_to_nav = true;
    children.push_back(ring);

    EqsQuery query;
    query.generator = make_composite_generator(std::move(children));
    query.tests.push_back(make_path_distance_test(20.0f));
    query.best_n = 0;

    EqsContext context = make_context();
    context.navmesh = &navmesh;
    const EqsResult result = run_eqs(query, context);

    REQUIRE(result.generated == 13); // 9 grid points + 4 ring points
    CHECK(result.composite_mismatches == 0);
    CHECK(result.items.size() == 13);
    for (const EqsItem& item : result.items) {
        CHECK(item.kind == EqsItemKind::Nav);
        CHECK(item.test_scores.size() == 1);
    }
 // The kind is a per-item fact a caller can read, so a mixed composite's
 // guarantee would have been visible; it never gets that far because the
 // composite refuses to flatten.
    const EqsCompositeReport report = eqs_inspect_composite(query.generator);
    CHECK(report.flattened);
    CHECK(report.composite_count == 1);
    CHECK(report.mismatch_count == 0);
    REQUIRE(report.child_kinds.size() == 2);
    CHECK(report.child_kinds[0] == EqsItemKind::Nav);
    CHECK(report.child_kinds[1] == EqsItemKind::Nav);
    CHECK(eqs_generator_item_kind(query.generator) == EqsItemKind::Nav);
}

TEST_CASE(ai_eqs_composite_respects_the_item_cap) {
 // A composite whose children together exceed the cap stops at the cap, in
 // flattening order, and says it truncated nothing about the children it never
 // reached - the same deterministic bound every other generator has.
    Array<EqsGenerator> children;
    for (u32 index = 0; index < 8; ++index) {
        const Vec3 center{static_cast<f32>(index) * 8.0f, 0.0f, 0.0f};
        children.push_back(make_grid_generator(center, Vec3{6.0f, 0.0f, 6.0f}, 1.0f));
    }
    EqsQuery query;
    query.generator = make_composite_generator(std::move(children));
    query.best_n = 0;

    const EqsResult result = run_eqs(query, make_context());
    CHECK(result.generated == kEqsMaxItems);
    CHECK(result.items.size() == kEqsMaxItems);
    for (usize index = 0; index < result.items.size(); ++index) {
        CHECK(result.items[index].index == static_cast<u32>(index));
        CHECK(result.items[index].kind == EqsItemKind::Plane);
    }
 // The first child is fully inside the cap, so the cap bites on a later one and
 // the flattening order is what decides which items survive.
    CHECK(result.items[0].location.x < 0.0f);
}

TEST_CASE(ai_eqs_composite_empty_and_leaf_reports) {
 // An empty composite is a malformed composite, not a crash and not an item.
    EqsQuery query;
    query.generator = make_composite_generator({});
    query.tests.push_back(make_distance_test(10.0f));
    const EqsResult empty = run_eqs(query, make_context());
    CHECK(empty.generated == 0);
    CHECK(empty.items.empty());
    CHECK(empty.composite_mismatches == 1);
    CHECK(!eqs_composite_is_flattened(query.generator));
    const EqsCompositeReport empty_report = eqs_inspect_composite(query.generator);
    CHECK(!empty_report.flattened);
    CHECK(empty_report.mismatch_count == 1);
    CHECK(empty_report.child_kinds.empty());

 // A non-composite generator is not flattened by the rule: it is a leaf, and the
 // inspection view of it reports nothing rather than inventing a composite.
    const EqsGenerator leaf = make_ring_generator(Vec3{}, 5.0f, 8);
    CHECK(eqs_composite_is_flattened(leaf));
    CHECK(eqs_generator_item_kind(leaf) == EqsItemKind::Plane);
    const EqsCompositeReport leaf_report = eqs_inspect_composite(leaf);
    CHECK(leaf_report.composite_count == 0);
    CHECK(leaf_report.mismatch_count == 0);
    CHECK(leaf_report.child_kinds.empty());
}

namespace {

// Mirrors the runtime's ordering rule (engine/ai/src/Eqs.cpp): scores are compared in
// buckets of kScoreEpsilon, then by generation index. Kept here so the test asserts the
// documented total order rather than any particular libc++ sort behaviour.
[[nodiscard]] i64 score_bucket(f32 score) {
    constexpr f32 epsilon = 1.0e-6f;
 // No integer-literal suffix: `i64` is not a C++ suffix (GCC rejects it as
 // "invalid suffix 'i64' on integer constant" while clang accepts it), and the
 // value fits in i64, so the declared type already carries the width.
    constexpr i64 limit = 1'000'000'000'000;
    if (std::isnan(score)) {
        return -limit;
    }
    const f64 scaled = static_cast<f64>(score) / static_cast<f64>(epsilon);
    if (!std::isfinite(scaled)) {
        return scaled > 0.0 ? limit : -limit;
    }
    if (scaled >= static_cast<f64>(limit)) {
        return limit;
    }
    if (scaled <= -static_cast<f64>(limit)) {
        return -limit;
    }
    return static_cast<i64>(std::llround(scaled));
}

} // namespace

TEST_CASE(ai_eqs_grid_step_count_is_clamped_without_undefined_behaviour) {
 // extent / spacing above u32 range used to be converted straight to u32, which is
 // undefined behaviour: a 1e9 extent with a 1e-9 spacing produced a single point
 // instead of the capped grid, and a NaN extent produced NaN candidates that every
 // filter accepted.
    {
        EqsQuery query;
        query.generator = make_grid_generator(Vec3{}, Vec3{1.0e9f, 0.0f, 1.0e9f}, 1.0e-9f);
        const EqsResult result = run_eqs(query, make_context());
        CHECK(result.generated == kEqsMaxItems);
        for (const EqsItem& item : result.items) {
            CHECK(std::isfinite(item.location.x));
            CHECK(std::isfinite(item.location.z));
        }
    }

    {
        EqsQuery query;
        query.generator = make_grid_generator(Vec3{}, Vec3{std::nanf(""), 0.0f, 1.0f}, 1.0f);
        const EqsResult result = run_eqs(query, make_context());
        CHECK(result.generated == 0);
        CHECK(result.items.empty());
    }

    {   // Unchanged for ordinary geometry: 21 x 21 points at spacing 1.
        EqsQuery query;
        query.generator = make_grid_generator(Vec3{}, Vec3{10.0f, 0.0f, 10.0f}, 1.0f);
        const EqsResult result = run_eqs(query, make_context());
        CHECK(result.generated == 441);
    }

    {   // A zero or negative spacing still generates nothing.
        for (f32 spacing : {0.0f, -1.0f}) {
            EqsQuery query;
            query.generator = make_grid_generator(Vec3{}, Vec3{4.0f, 0.0f, 4.0f}, spacing);
            const EqsResult result = run_eqs(query, make_context());
            CHECK(result.generated == 0);
        }
    }
}

TEST_CASE(ai_eqs_near_equal_scores_keep_a_total_order) {
 // Three candidates whose scores sit within 1.5 * kScoreEpsilon of each other, with the
 // generation index running opposite to the score. The old comparator ("difference
 // above epsilon -> score, otherwise index") is not transitive: it says first < second
 // and second < third by index, yet third < first by score - a cycle, which is
 // undefined behaviour for std::stable_sort. The result must be a total order and must
 // not change between runs.
    EqsQuery query;
    query.generator = make_grid_generator(Vec3{5.0f, 0.0f, 0.0f}, Vec3{0.000012f, 0.0f, 0.0f},
                                         0.000006f);
    query.tests.push_back(make_distance_test(10.0f, 1.0f));

 // Query 10 m away, so the generated x order runs from farthest to nearest.
    const EqsContext context = make_context(Vec3{10.0f, 0.0f, 0.0f});
    const EqsResult first = run_eqs(query, context);
    const EqsResult second = run_eqs(query, context);
    REQUIRE(first.items.size() >= 3);
    REQUIRE(first.items.size() == second.items.size());

    for (usize index = 1; index < first.items.size(); ++index) {
        const EqsItem& previous = first.items[index - 1];
        const EqsItem& current = first.items[index];
        const i64 previous_bucket = score_bucket(previous.score);
        const i64 current_bucket = score_bucket(current.score);
        CHECK(previous_bucket >= current_bucket);
        if (previous_bucket == current_bucket) {
            CHECK(previous.index < current.index); // ties break by generation order
        }
    }
    for (usize index = 0; index < first.items.size(); ++index) {
        CHECK(first.items[index].index == second.items[index].index);
        CHECK(first.items[index].score == second.items[index].score);
    }
}
