// Tests for the partition lane: the spatial hash, its cell identity and state,
// the streaming schedule and the broad-phase query. One case per invariant of
// docs/design/world-partition-notes.md (Room A reference reading; two-room
// clean-room split). Headless by construction: no I/O, no ECS, no renderer.
#include "whale/partition/Partition.h"

#include "test_framework.h"

#include <algorithm>
#include <limits>
#include <set>
#include <vector>

namespace {

using namespace whale;
using whale::partition::CellCoord;
using whale::partition::CellId;
using whale::partition::CellState;
using whale::partition::Grid;
using whale::partition::Partition;
using whale::partition::StreamingSource;

// A small grid: 4 base cells per axis, 3 levels, centred on the origin.
Grid::Desc make_desc(const char* name = "test") {
    Grid::Desc desc{};
    desc.name = name;
    desc.origin = Vec2(0.0f, 0.0f);
    desc.base_cell_size = 100;
    desc.loading_range = 200;
    desc.world_extent = 400.0f;
    desc.max_level_count = 32;
    return desc;
}

// Two levels: the always-loaded cell is {0,0,1}, whose legacy key collides with
// the level-0 cell {256,0,0} (both pack to 0x10000000000).
Grid::Desc make_collision_desc(const char* name = "collision") {
    Grid::Desc desc = make_desc(name);
    desc.world_extent = 200.0f;
    return desc;
}

// RAII around the process-wide switch; counters are reset explicitly by each
// case so a gate toggle inside a case does not clear another case's evidence.
struct CollisionGate {
    explicit CollisionGate(bool enabled) : previous_(partition::collision_guard_enabled()) {
        partition::set_collision_guard_enabled(enabled);
    }
    ~CollisionGate() { partition::set_collision_guard_enabled(previous_); }
    CollisionGate(const CollisionGate&) = delete;
    CollisionGate& operator=(const CollisionGate&) = delete;

    bool previous_;
};

StreamingSource colliding_source(CellState state, u32 priority) {
    StreamingSource source{};
    source.position = Vec2(25550.0f, -50.0f);  // inside level-0 cell {256,0,0}
    source.radius = 5.0f;
    source.priority = priority;
    source.target_state = state;
    return source;
}

const Partition::CellRequest* find_request(const std::vector<Partition::CellRequest>& list,
                                           const CellCoord& coord) {
    for (const Partition::CellRequest& request : list) {
        if (request.coord == coord) {
            return &request;
        }
    }
    return nullptr;
}

bool same_requests(const std::vector<Partition::CellRequest>& a,
                   const std::vector<Partition::CellRequest>& b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!(a[i].id == b[i].id && a[i].coord == b[i].coord && a[i].state == b[i].state &&
              a[i].priority == b[i].priority &&
              a[i].distance_squared == b[i].distance_squared)) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE(partition_coord_of_is_single_valued) {
    Grid grid;
    REQUIRE(grid.create(make_desc("coord")));
    REQUIRE(grid.level_count() == 3);  // extent 400 / base 100 = 4 = 2^2

    // One coordinate per position, and a re-ask of the same position gives the
    // same coordinate: single-valued by construction (invariant 1).
    const CellCoord a = grid.coord_of(0, Vec2(37.0f, -12.0f));
    const CellCoord b = grid.coord_of(0, Vec2(37.0f, -12.0f));
    CHECK(a == b);
    CHECK(a.level == 0);
    // The grid is origin-centred: 4 cells per axis means [-200, 200).
    CHECK(a.x == 2);  // floor((37 + 200) / 100)
    CHECK(a.y == 1);  // floor((-12 + 200) / 100)
    // Floor division: a position exactly on a boundary belongs to the upper cell.
    CHECK(grid.coord_of(0, Vec2(100.0f, 100.0f)).x == 3);
    CHECK(grid.coord_of(0, Vec2(99.999f, 99.999f)).x == 2);

    // A coordinate resolves to at most one stored cell per level.
    Partition partition;
    REQUIRE(partition.create(make_desc("cells")));
    const CellId first = partition.touch_cell(a);
    const CellId again = partition.touch_cell(a);
    CHECK(first == again);
    CHECK(partition.cell_count() == 1);
}

TEST_CASE(partition_bounds_tile_without_overlap) {
    Grid grid;
    REQUIRE(grid.create(make_desc("bounds")));
    const u32 size = grid.cell_size(0);
    CHECK(size == 100);
    CHECK(grid.level_size(0) == 400.0f);

    // Closed boxes at one cell size, and neighbouring cells share exactly an
    // edge: no interior overlap is possible (invariant 2).
    for (i32 x = 0; x < 4; ++x) {
        for (i32 y = 0; y < 4; ++y) {
            CellCoord coord{};
            coord.x = x;
            coord.y = y;
            coord.level = 0;
            const AABB bounds = grid.bounds_of(0, coord);
            CHECK(bounds.max.x - bounds.min.x == static_cast<f32>(size));
            CHECK(bounds.max.y - bounds.min.y == static_cast<f32>(size));
        }
    }
    CellCoord left{};
    left.x = 1;
    left.y = 2;
    CellCoord right{};
    right.x = 2;
    right.y = 2;
    const AABB a = grid.bounds_of(0, left);
    const AABB b = grid.bounds_of(0, right);
    CHECK(a.max.x == b.min.x);  // touching, not overlapping
    CHECK(a.min.x < b.min.x);
    // The union of the base level covers the extent exactly.
    const f32 covered = static_cast<f32>(grid.grid_size(0)) * static_cast<f32>(size);
    CHECK(covered == grid.level_size(0));
}

TEST_CASE(partition_coords_and_bounds_round_trip) {
    Grid grid;
    REQUIRE(grid.create(make_desc("round")));
    // The bounds of a coordinate contain any position in it, and the centre of a
    // cell maps back to that cell's coordinate (invariant 3).
    for (i32 x = -5; x <= 5; ++x) {
        for (i32 y = -5; y <= 5; ++y) {
            CellCoord coord{};
            coord.x = x;
            coord.y = y;
            coord.level = 0;
            const AABB bounds = grid.bounds_of(0, coord);
            const CellCoord inside = grid.coord_of(0, Vec2(bounds.min.x + 1.0f,
                                                          bounds.min.y + 1.0f));
            CHECK(inside == coord);
            CHECK(grid.coord_of(0, grid.center_of(0, coord)) == coord);
        }
    }
}

TEST_CASE(partition_level_geometry_is_derived_from_the_extent) {
    Grid grid;
    REQUIRE(grid.create(make_desc("levels")));
    CHECK(grid.level_count() == 3);
    CHECK(grid.cell_size(0) == 100);
    CHECK(grid.cell_size(1) == 200);  // size(L+1) == 2 * size(L)
    CHECK(grid.cell_size(2) == 400);
    CHECK(grid.grid_size(0) == 4);
    CHECK(grid.grid_size(1) == 2);
    CHECK(grid.grid_size(2) == 1);

    // The level count comes from (extent, base cell size) alone: the same
    // description gives the same table twice, and a bigger extent adds a level
    // (invariant 4).
    Grid again;
    REQUIRE(again.create(make_desc("levels")));
    CHECK(again.level_count() == grid.level_count());

    Grid bigger;
    Grid::Desc desc = make_desc("bigger");
    desc.world_extent = 800.0f;
    REQUIRE(bigger.create(desc));
    CHECK(bigger.level_count() == 4);
    CHECK(bigger.cell_size(0) == 100);
    CHECK(bigger.cell_size(3) == 800);

    // Past the cap the grid refuses, so the cell key stays exact.
    Grid capped;
    Grid::Desc tiny = make_desc("tiny");
    tiny.max_level_count = 2;
    tiny.world_extent = 400.0f;
      CHECK(!capped.create(tiny));  // 3 levels needed; the cap is 2 -> refused
    CHECK(!capped.is_valid());
}

TEST_CASE(partition_in_range_is_measured_against_cell_bounds) {
    Grid grid;
    REQUIRE(grid.create(make_desc("distance")));
    const u32 size = grid.cell_size(0);
    CellCoord centre{};
    centre.x = 2;
    centre.y = 2;
    centre.level = 0;

    // A shape inside the cell intersects it.
    CHECK(grid.shape_intersects_cell(0, centre, grid.center_of(0, centre), 10.0f));
    // A shape whose closest point on the box is inside its radius intersects it,
    // even though no part of the shape is inside the cell: a corner touch still
    // includes the cell (invariant 5).
    const AABB bounds = grid.bounds_of(0, centre);
    CHECK(grid.shape_intersects_cell(0, centre, Vec2(bounds.min.x - 5.0f, bounds.min.y), 6.0f));
    CHECK(grid.shape_intersects_cell(0, centre, Vec2(bounds.max.x + 1.0f, bounds.max.y - 1.0f),
                                     2.0f));
    // A shape that does not reach the box does not.
    CHECK(!grid.shape_intersects_cell(0, centre, Vec2(bounds.min.x - 5.0f, bounds.min.y), 4.0f));
    CHECK(!grid.shape_intersects_cell(0, centre, Vec2(bounds.min.x + size * 3, bounds.min.y),
                                      10.0f));
}

TEST_CASE(partition_cell_state_is_total) {
    Partition partition;
    REQUIRE(partition.create(make_desc("state")));
    // An unknown cell reads unloaded, never half anything (invariant 6).
    CellCoord coord{};
    coord.x = 1;
    coord.y = 1;
    CHECK(partition.cell_state(partition.grid().cell_id(coord)) == CellState::Unloaded);

    const CellId id = partition.touch_cell(coord);
    CHECK(partition.has_cell(id));
    CHECK(partition.cell_state(id) == CellState::Unloaded);
    CHECK(partition.set_cell_state(id, CellState::Loaded));
    CHECK(partition.cell_state(id) == CellState::Loaded);
    CHECK(partition.set_cell_state(id, CellState::Activated));
    CHECK(partition.cell_state(id) == CellState::Activated);
    // Setting an unknown cell's state fails rather than inventing one.
    CellCoord other{};
    other.x = 3;
    other.y = 0;
    CHECK(!partition.set_cell_state(partition.grid().cell_id(other), CellState::Loaded));
    CHECK(partition.cell_state(partition.grid().cell_id(other)) == CellState::Unloaded);
    CHECK(partition.coord_of_cell(id) == coord);
}

TEST_CASE(partition_cell_identity_is_a_content_hash) {
    // Identical parameters give identical ids, and different ones give
    // different ids: no pointer, timestamp or run counter participates
    // (invariant 7).
    Grid grid;
    REQUIRE(grid.create(make_desc("identity")));
    Grid same;
    REQUIRE(same.create(make_desc("identity")));
    Grid renamed;
    REQUIRE(renamed.create(make_desc("other")));

    CellCoord coord{};
    coord.x = 2;
    coord.y = 1;
    coord.level = 0;
    CHECK(grid.cell_id(coord).value == same.cell_id(coord).value);
    CHECK(grid.cell_id(coord).value != renamed.cell_id(coord).value);

    CellCoord other{};
    other.x = 2;
    other.y = 2;
    CHECK(grid.cell_id(coord).value != grid.cell_id(other).value);
    // A different cell size at the same coordinate is a different cell.
    CellCoord level_two = coord;
    level_two.level = 2;
    CHECK(grid.cell_id(coord).value != grid.cell_id(level_two).value);
}

TEST_CASE(partition_the_load_list_is_a_pure_function_of_the_sources) {
    // Adding or removing a source changes the in-range set by exactly the cells
    // that shape intersects; duplicates are idempotent (invariant 8).
    Partition partition;
    REQUIRE(partition.create(make_desc("sources")));
    const CellCoord around{2, 2, 0};

    StreamingSource near{};
    near.position = Vec2(100.0f, 100.0f);  // inside the (2,2) cell
    near.radius = 10.0f;
    near.priority = 64;
    near.target_state = CellState::Activated;
    partition.add_source(near);
    partition.add_source(near);  // a duplicate changes nothing
    CHECK(partition.source_count() == 1);

    const std::vector<Partition::CellRequest> one = partition.compute_load_list();
    const std::size_t with_one = one.size();
    // The always-loaded cell plus the source's cell.
    bool has_centre = false;
    for (const Partition::CellRequest& request : one) {
        if (request.coord == around) {
            has_centre = true;
            CHECK(request.state == CellState::Activated);
            CHECK(request.priority == 64);
        }
    }
    CHECK(has_centre);
    CHECK(with_one >= 1);

    StreamingSource far{};
    far.position = Vec2(-100.0f, -100.0f);
    far.radius = 50.0f;
    far.priority = 200;
    far.target_state = CellState::Loaded;
    partition.add_source(far);
    CHECK(partition.source_count() == 2);
    const std::vector<Partition::CellRequest> two = partition.compute_load_list();
    // The far source's shape adds its own cells; the set only grows by the cells
    // it intersects.
    CHECK(two.size() > with_one);
    bool has_far = false;
    for (const Partition::CellRequest& request : two) {
        if (request.coord == partition.grid().coord_of(0, Vec2(-150.0f, -150.0f))) {
            has_far = true;
            CHECK(request.state == CellState::Loaded);
            CHECK(request.priority == 200);
        }
    }
    CHECK(has_far);

    // Re-asking with the same sources gives the identical list, in the same
    // order: the schedule is pure.
    const std::vector<Partition::CellRequest> repeat = partition.compute_load_list();
    CHECK(repeat.size() == two.size());
    for (std::size_t i = 0; i < two.size(); ++i) {
        CHECK(repeat[i].id == two[i].id);
        CHECK(repeat[i].state == two[i].state);
        CHECK(repeat[i].coord == two[i].coord);
    }

    // Removing the sources leaves exactly the always-loaded cell.
    partition.clear_sources();
    const std::vector<Partition::CellRequest> empty = partition.compute_load_list();
    CHECK(empty.size() == 1);
    CHECK(empty.front().coord == partition.grid().always_loaded_cell());
    CHECK(empty.front().state == CellState::Activated);
}

TEST_CASE(partition_the_query_is_exact_and_complete) {
    Partition partition;
    REQUIRE(partition.create(make_desc("query")));
    const Grid& grid = partition.grid();

    // Entities at the cell grid's corners and across a cell boundary.
    const Partition::EntityId inside = 1;
    const Partition::EntityId straddling = 2;
    const Partition::EntityId far = 3;
    AABB box{};
    box.min = Vec3(0.0f, 0.0f, 0.0f);
    box.max = Vec3(10.0f, 10.0f, 10.0f);
    CHECK(partition.register_entity(inside, box));
    box.min = Vec3(190.0f, 190.0f, 0.0f);
    box.max = Vec3(205.0f, 205.0f, 10.0f);  // straddles the cell edge at 200
    CHECK(partition.register_entity(straddling, box));
    box.min = Vec3(-150.0f, 150.0f, 0.0f);
    box.max = Vec3(-140.0f, 160.0f, 10.0f);
    CHECK(partition.register_entity(far, box));
    CHECK(partition.registered_entity_count() == 3);

    // A query shape covering only the first entity returns only it: none wholly
    // outside is returned, and the one that straddles the far edge is not
    // (invariant 9).
    AABB query{};
    query.min = Vec3(-5.0f, -5.0f, 0.0f);
    query.max = Vec3(15.0f, 15.0f, 0.0f);
    const std::vector<Partition::EntityId> hits = partition.query(query);
    CHECK(hits.size() == 1);
    CHECK(hits.front() == inside);
    // The conservative visit saw at least the returned entity.
    CHECK(partition.last_query_visited() >= 1);
    (void)grid;

    // A query overlapping the straddling entity returns it too.
    AABB wide{};
    wide.min = Vec3(195.0f, 195.0f, 0.0f);
    wide.max = Vec3(210.0f, 210.0f, 0.0f);
    const std::vector<Partition::EntityId> wide_hits = partition.query(wide);
    CHECK(wide_hits.size() == 1);
    CHECK(wide_hits.front() == straddling);

    // A query that covers the whole grid returns all three.
    AABB all{};
    all.min = Vec3(-200.0f, -200.0f, -10.0f);
    all.max = Vec3(200.0f, 200.0f, 10.0f);
    CHECK(partition.query(all).size() == 3);
}

TEST_CASE(partition_registration_is_idempotent_and_unregister_is_total) {
    Partition partition;
    REQUIRE(partition.create(make_desc("hygiene")));
    const Partition::EntityId entity = 7;
    AABB bounds{};
    bounds.min = Vec3(50.0f, 50.0f, 0.0f);
    bounds.max = Vec3(150.0f, 150.0f, 5.0f);  // spans several base cells
    CHECK(partition.register_entity(entity, bounds));
    // A second registration of the same id leaves it present exactly once
    // (invariant 10).
    CHECK(partition.register_entity(entity, bounds));
    CHECK(partition.registered_entity_count() == 1);
    AABB whole{};
    whole.min = Vec3(-200.0f, -200.0f, -10.0f);
    whole.max = Vec3(200.0f, 200.0f, 10.0f);
    CHECK(partition.query(whole).size() == 1);

    // Unregistering removes it from every cell it occupied, so no lookup can
    // return it afterwards, and a second unregister is a no-op.
    CHECK(partition.unregister_entity(entity));
    CHECK(partition.query(whole).empty());
    CHECK(!partition.unregister_entity(entity));
    CHECK(partition.registered_entity_count() == 0);
}

TEST_CASE(partition_one_top_level_cell_is_always_loaded) {
    // Exactly one top-level cell is always-loaded and never requested to
    // unload (invariant 11).
    Partition partition;
    REQUIRE(partition.create(make_desc("always")));
    const Grid& grid = partition.grid();
    CHECK(grid.grid_size(grid.level_count() - 1) == 1);  // one cell at the top level
    const CellCoord always = grid.always_loaded_cell();
    CHECK(always.level == grid.level_count() - 1);
    CHECK(always.x == 0);
    CHECK(always.y == 0);

    // It is in the load list as activated, whatever the sources say.
    const CellId id = partition.touch_cell(always);
    CHECK(partition.set_cell_state(id, CellState::Activated));
    CHECK(!partition.set_cell_state(id, CellState::Loaded));  // refused
    CHECK(partition.cell_state(id) == CellState::Activated);

    StreamingSource source{};
    source.position = Vec2(150.0f, 150.0f);
    source.radius = 20.0f;
    source.priority = 0;
    source.target_state = CellState::Loaded;
    partition.add_source(source);
    const std::vector<Partition::CellRequest> list = partition.compute_load_list();
    bool found = false;
    for (const Partition::CellRequest& request : list) {
        if (request.coord == always) {
            found = true;
            CHECK(request.state == CellState::Activated);
        }
    }
    CHECK(found);

    // And applying the list keeps it activated while a far cell unloads.
    CellCoord far{};
    far.x = 0;
    far.y = 0;
    far.level = 0;
    const CellId far_id = partition.touch_cell(far);
    CHECK(partition.set_cell_state(far_id, CellState::Activated));
    CHECK(partition.apply_load_list() != 0u);
    CHECK(partition.cell_state(id) == CellState::Activated);
    CHECK(partition.cell_state(far_id) == CellState::Unloaded);
}

TEST_CASE(partition_a_bad_description_is_refused) {
    // Guards: the base cell size, extent and origin must be usable, and the
    // level count must stay inside the cap (budgets section of the spec).
    Grid grid;
    Grid::Desc bad_size = make_desc("guard");
    bad_size.base_cell_size = 0;
    CHECK(!grid.create(bad_size));
    CHECK(!grid.is_valid());

    Grid::Desc zero_extent = make_desc("guard");
    zero_extent.world_extent = 0.0f;
    CHECK(!grid.create(zero_extent));

    Grid::Desc negative = make_desc("guard");
    negative.world_extent = -1.0f;
    CHECK(!grid.create(negative));

    Grid::Desc nan_origin = make_desc("guard");
    nan_origin.origin = Vec2(std::numeric_limits<f32>::quiet_NaN(), 0.0f);
    CHECK(!grid.create(nan_origin));

    // A tiny cell against a huge extent would need more levels than the cap.
    Grid::Desc capped = make_desc("guard");
    capped.base_cell_size = 1;
    capped.world_extent = 1.0e12f;
    capped.max_level_count = 32;
    CHECK(!grid.create(capped));

    // The cap itself: 3 levels are needed, so a cap of 2 refuses.
    Grid::Desc under_cap = make_desc("guard");
    under_cap.max_level_count = 2;
    CHECK(!grid.create(under_cap));
    Grid capped_grid;
    CHECK(!capped_grid.create(under_cap));
    CHECK(!capped_grid.is_valid());

    // The service refuses an invalid description instead of half-creating.
    Partition partition;
    CHECK(!partition.create(bad_size));
    CHECK(!partition.is_valid());
    CHECK(!partition.create(zero_extent));
}

// --- opt-in collision guard ----------------
// The guarded key is a 128-bit pair key; the legacy 64-bit packing folds level
// bits into x bits, so two distinct cells can alias and one request is lost.

TEST_CASE(partition_collision_oracle_keeps_both_cells) {
    CollisionGate on(true);
    partition::reset_collision_stats();
    const CellCoord level0_cell{256, 0, 0};
    const CellCoord always_cell{0, 0, 1};

    // The oracle pair: identical legacy keys, distinct guarded keys.
    const u64 legacy_a = partition::legacy_cell_key(level0_cell);
    const u64 legacy_b = partition::legacy_cell_key(always_cell);
    CHECK(legacy_a == legacy_b);
    CHECK(legacy_a == 0x10000000000ull);
    CHECK(!(partition::collision_safe_key(level0_cell) == partition::collision_safe_key(always_cell)));

    Partition partition;
    REQUIRE(partition.create(make_collision_desc("oracle")));
    CHECK(partition.grid().always_loaded_cell() == always_cell);
    partition.add_source(colliding_source(CellState::Loaded, 64));
    const std::vector<Partition::CellRequest> list = partition.compute_load_list();
    // Both requests survive, each with its own coordinate.
    const Partition::CellRequest* source_request = find_request(list, level0_cell);
    const Partition::CellRequest* always_request = find_request(list, always_cell);
    REQUIRE(source_request != nullptr);
    REQUIRE(always_request != nullptr);
    CHECK(source_request->state == CellState::Loaded);
    CHECK(source_request->priority == 64);
    CHECK(always_request->state == CellState::Activated);
    CHECK(always_request->priority == 0);
    const partition::CollisionStats gated = partition::collision_stats();
    CHECK(gated.collisions_detected >= 1);
    CHECK(gated.requests_retained >= 1);
    CHECK(gated.requests_dropped == 0);

    // Gate OFF: the legacy merge keeps one slot, whose coordinate is the FIRST
    // one merged (the source cell) even though the always-loaded request's
    // state/priority overwrote it. No counter is touched when the gate is off.
    {
        CollisionGate off(false);
        const std::vector<Partition::CellRequest> legacy_list = partition.compute_load_list();
        const Partition::CellRequest* survivor = find_request(legacy_list, level0_cell);
        REQUIRE(survivor != nullptr);
        CHECK(find_request(legacy_list, always_cell) == nullptr);
        CHECK(survivor->coord == level0_cell);
        CHECK(survivor->state == CellState::Activated);
        CHECK(survivor->priority == 0);
        const partition::CollisionStats unchanged = partition::collision_stats();
        CHECK(unchanged.collisions_detected == gated.collisions_detected);
        CHECK(unchanged.requests_retained == gated.requests_retained);
        CHECK(unchanged.requests_dropped == 0);
    }
}

TEST_CASE(partition_always_loaded_cell_survives_a_colliding_source) {
    CollisionGate on(true);
    partition::reset_collision_stats();
    Partition partition;
    REQUIRE(partition.create(make_collision_desc("always-collision")));
    const CellCoord always = partition.grid().always_loaded_cell();
    const CellId always_id = partition.touch_cell(always);
    CHECK(partition.set_cell_state(always_id, CellState::Activated));

    partition.add_source(colliding_source(CellState::Loaded, 64));
    CHECK(partition.apply_load_list() >= 1);
    CHECK(partition.cell_state(always_id) == CellState::Activated);
    CHECK(partition.cell_state(partition.grid().cell_id(CellCoord{256, 0, 0})) ==
          CellState::Loaded);
    CHECK(partition::collision_stats().requests_dropped == 0);
}

TEST_CASE(partition_colliding_requests_keep_their_own_priority_and_distance) {
    CollisionGate on(true);
    partition::reset_collision_stats();
    const CellCoord source_cell{256, 0, 0};
    const CellCoord always_cell{0, 0, 1};

    // Two requests whose legacy keys collide: a real source (priority 200) and
    // the always-loaded synthetic request (priority 0). A stronger source on the
    // SAME cell wins by priority; the colliding cell keeps its own winner.
    Partition partition;
    REQUIRE(partition.create(make_collision_desc("priority")));
    StreamingSource weak = colliding_source(CellState::Loaded, 200);
    StreamingSource strong = colliding_source(CellState::Activated, 64);
    strong.position = Vec2(25560.0f, -50.0f);  // distinct shape, so both are kept
    partition.add_source(weak);
    partition.add_source(strong);
    const std::vector<Partition::CellRequest> list = partition.compute_load_list();
    const Partition::CellRequest* winner = find_request(list, source_cell);
    const Partition::CellRequest* always_request = find_request(list, always_cell);
    REQUIRE(winner != nullptr);
    REQUIRE(always_request != nullptr);
    CHECK(winner->priority == 64);
    CHECK(winner->state == CellState::Activated);
    CHECK(always_request->priority == 0);
    CHECK(always_request->state == CellState::Activated);
    CHECK(partition::collision_stats().collisions_detected >= 1);

    // Distance still breaks same-priority ties on one exact cell: the request
    // from inside the cell beats the one just outside it.
    Partition distance_partition;
    REQUIRE(distance_partition.create(make_collision_desc("distance")));
    StreamingSource inside = colliding_source(CellState::Activated, 32);
    StreamingSource outside = colliding_source(CellState::Loaded, 32);
    outside.position = Vec2(25499.0f, -50.0f);  // 1 world unit from the cell
    distance_partition.add_source(inside);
    distance_partition.add_source(outside);
    const std::vector<Partition::CellRequest> distance_list =
        distance_partition.compute_load_list();
    const Partition::CellRequest* closest = find_request(distance_list, source_cell);
    REQUIRE(closest != nullptr);
    CHECK(closest->priority == 32);
    CHECK(closest->state == CellState::Activated);
    CHECK(closest->distance_squared == 0.0f);
}

TEST_CASE(partition_entity_buckets_are_isolated_under_collision_guard) {
    CollisionGate on(true);
    partition::reset_collision_stats();
    Partition partition;
    REQUIRE(partition.create(make_desc("buckets")));

    // Two level-0 bucket coordinates that alias under the legacy packing:
    // {0, INT32_MIN, 0} -> y's top bit becomes x bit 0, colliding with {1,0,0}.
    const CellCoord cell_a{0, -2147483647 - 1, 0};
    const CellCoord cell_b{1, 0, 0};
    CHECK(partition::legacy_cell_key(cell_a) == partition::legacy_cell_key(cell_b));
    CHECK(!(partition::collision_safe_key(cell_a) == partition::collision_safe_key(cell_b)));

    AABB bounds_a{};
    bounds_a.min = Vec3(-150.0f, -214748364800.0f, 0.0f);
    bounds_a.max = Vec3(-149.0f, -214748364800.0f, 10.0f);
    AABB bounds_b{};
    bounds_b.min = Vec3(-50.0f, -150.0f, 0.0f);
    bounds_b.max = Vec3(-49.0f, -149.0f, 10.0f);
    CHECK(partition.register_entity(1, bounds_a));
    CHECK(partition.register_entity(2, bounds_b));

    AABB query_b{};
    query_b.min = Vec3(-99.0f, -199.0f, -10.0f);
    query_b.max = Vec3(-1.0f, -101.0f, 10.0f);
    std::vector<Partition::EntityId> hits = partition.query(query_b);
    CHECK(hits.size() == 1);
    CHECK(hits.front() == 2);
    // Only the guarded bucket's candidate was visited; under the legacy alias
    // both entities would share a bucket and be visited here.
    CHECK(partition.last_query_visited() == 1);

    // Unregistering one entity leaves the other bucket intact.
    CHECK(partition.unregister_entity(2));
    CHECK(partition.registered_entity_count() == 1);
    CHECK(partition.query(query_b).empty());
    AABB query_a{};
    query_a.min = Vec3(-199.0f, -214748364800.0f, -10.0f);
    query_a.max = Vec3(-101.0f, -214748364800.0f, 10.0f);
    hits = partition.query(query_a);
    CHECK(hits.size() == 1);
    CHECK(hits.front() == 1);
}

TEST_CASE(partition_gated_schedule_is_deterministic_after_source_replay) {
    CollisionGate on(true);
    partition::reset_collision_stats();
    const StreamingSource source = colliding_source(CellState::Loaded, 64);

    Partition first;
    REQUIRE(first.create(make_collision_desc("determinism")));
    first.add_source(source);
    const std::vector<Partition::CellRequest> first_list = first.compute_load_list();
    const u32 first_changed = first.apply_load_list();

    Partition replay;
    REQUIRE(replay.create(make_collision_desc("determinism")));
    replay.add_source(source);
    const std::vector<Partition::CellRequest> replay_list = replay.compute_load_list();
    const u32 replay_changed = replay.apply_load_list();
    CHECK(same_requests(first_list, replay_list));
    CHECK(replay_changed == first_changed);
    CHECK(first_changed == 2);  // the always-loaded cell and the source cell were both new

    const partition::CollisionStats before = partition::collision_stats();
    replay.clear_sources();
    replay.add_source(source);  // re-add the identical source
    CHECK(same_requests(first_list, replay.compute_load_list()));
    CHECK(replay.apply_load_list() == 0);  // no state change on replay
    const partition::CollisionStats after = partition::collision_stats();
    // A fresh walk resolves two aliased legacy keys (the source cell and the
    // always-loaded cell), so both diagnostics advance by two.
    CHECK(after.collisions_detected - before.collisions_detected == 2u);
    CHECK(after.requests_retained - before.requests_retained == 2u);
    CHECK(after.requests_dropped == 0);
}

TEST_CASE(partition_gate_off_keeps_legacy_collision_drop) {
    CollisionGate off(false);
    partition::reset_collision_stats();
    const CellCoord level0_cell{256, 0, 0};
    const CellCoord always_cell{0, 0, 1};
    CHECK(partition::legacy_cell_key(level0_cell) == partition::legacy_cell_key(always_cell));

    Partition partition;
    REQUIRE(partition.create(make_collision_desc("legacy")));
    partition.add_source(colliding_source(CellState::Loaded, 64));
    const std::vector<Partition::CellRequest> list = partition.compute_load_list();
    CHECK(list.size() == 1);  // the legacy collision dropped one request
    const Partition::CellRequest* survivor = find_request(list, level0_cell);
    REQUIRE(survivor != nullptr);
    CHECK(find_request(list, always_cell) == nullptr);
    CHECK(survivor->coord == level0_cell);      // merge never replaces the stored coord
    CHECK(survivor->state == CellState::Activated);
    CHECK(survivor->priority == 0);
    const partition::CollisionStats stats = partition::collision_stats();
    CHECK(stats.collisions_detected == 0);
    CHECK(stats.requests_retained == 0);
    CHECK(stats.requests_dropped == 0);

    // Legacy bucket alias: the two colliding cells share one bucket, so query
    // visits both entities as candidates (the exact filter still returns one).
    Partition buckets;
    REQUIRE(buckets.create(make_desc("legacy-buckets")));
    AABB bounds_a{};
    bounds_a.min = Vec3(-150.0f, -214748364800.0f, 0.0f);
    bounds_a.max = Vec3(-149.0f, -214748364800.0f, 10.0f);
    AABB bounds_b{};
    bounds_b.min = Vec3(-50.0f, -150.0f, 0.0f);
    bounds_b.max = Vec3(-49.0f, -149.0f, 10.0f);
    CHECK(buckets.register_entity(1, bounds_a));
    CHECK(buckets.register_entity(2, bounds_b));
    AABB query_b{};
    query_b.min = Vec3(-99.0f, -199.0f, -10.0f);
    query_b.max = Vec3(-1.0f, -101.0f, 10.0f);
    const std::vector<Partition::EntityId> hits = buckets.query(query_b);
    CHECK(hits.size() == 1);
    CHECK(hits.front() == 2);
    CHECK(buckets.last_query_visited() == 2);  // legacy aliasing: both candidates
}

// A handle that names no cell must be refused AND visible, not answered as if it
// had worked. ("stale and invalid spatial partition
// handles") ensures on exactly this case: Update/Remove on a stale or invalid
// handle reports instead of half-applying, and the handle is reset so a later
// operation cannot pick up the half state. Whale has no ensure, so the report is
// the counted rejection below plus a checked coordinate accessor.
//
// The hazard this closes is concrete: coord_of_cell() answers CellCoord{} for an
// unknown handle, and (0,0,0) is a REAL coordinate in every grid, so a stale
// handle silently aliases to the origin cell and a caller that feeds the answer
// into touch_cell() or bounds_of() acts on a cell the handle never named.
TEST_CASE(partition_unknown_cell_handle_is_refused_not_aliased) {
    Partition partition;
    REQUIRE(partition.create(make_desc("handles")));
    const Grid& grid = partition.grid();

    const CellCoord origin = grid.coord_of(0, Vec2(0.0f, 0.0f));
    const CellId real = partition.touch_cell(origin);
    REQUIRE(partition.has_cell(real));

    // A default-constructed id names nothing. Every operation on it must be
    // refused, and the refusal must be countable rather than silent.
    const CellId unknown{};
    CHECK(!partition.has_cell(unknown));
    CHECK(!partition.set_cell_state(unknown, CellState::Loaded));
    CHECK(partition.rejected_cell_operations() == 1u);

    // The state machine is untouched by the refused write, so nothing half-applied:
    // the origin cell is still unloaded, exactly as it was.
    CHECK(partition.cell_state(real) == CellState::Unloaded);
    CHECK(partition.set_cell_state(real, CellState::Loaded));
    CHECK(partition.cell_state(real) == CellState::Loaded);

    // The checked accessor reports the handle for what it is instead of aliasing
    // it to the origin coordinate.
    CellCoord coord{};
    CHECK(!partition.cell_coord(unknown, coord));
    CHECK(coord == CellCoord{});

    // A handle from a DIFFERENT grid (a different name, so a different identity
    // hash) is the other shape of stale handle, and it must be refused too.
    Partition other;
    REQUIRE(other.create(make_desc("elsewhere")));
    const CellId foreign = other.touch_cell(other.grid().coord_of(0, Vec2(0.0f, 0.0f)));
    CHECK(foreign != real);
    CHECK(!partition.has_cell(foreign));
    CHECK(!partition.set_cell_state(foreign, CellState::Activated));
    CHECK(partition.rejected_cell_operations() == 2u);
    CHECK(!partition.cell_coord(foreign, coord));

    // A live handle still round-trips through the checked accessor.
    CHECK(partition.cell_coord(real, coord));
    CHECK(coord == origin);

    // The legacy scalar accessor keeps its documented answer for an unknown
    // handle - behaviour is unchanged, only the hazard is now named in the
    // header and a checked alternative exists.
    CHECK(partition.coord_of_cell(unknown) == CellCoord{});

    // The refused writes never created a phantom cell either.
    CHECK(partition.cell_count() == 1u);
}

// A bucket whose last entity left is dropped instead of lingering as a stale

// spatial collections; here the observable cost of leaving it is that every later
// query visits a cell that holds nothing, and the bucket table keeps a slot
// occupied by it forever.
TEST_CASE(partition_emptied_bucket_is_dropped_not_left_stale) {
    Partition partition;
    REQUIRE(partition.create(make_desc("stale-bucket")));

    // Two entities in two different base cells.
    AABB a{};
    a.min = Vec3(-50.0f, -50.0f, 0.0f);
    a.max = Vec3(-40.0f, -40.0f, 5.0f);
    AABB b{};
    b.min = Vec3(50.0f, 50.0f, 0.0f);
    b.max = Vec3(60.0f, 60.0f, 5.0f);
    REQUIRE(partition.register_entity(1, a));
    REQUIRE(partition.register_entity(2, b));
    CHECK(partition.live_bucket_count() == 2u);
    CHECK(partition.registered_entity_count() == 2);

    // Removing one entity empties exactly one bucket, and that bucket goes.
    CHECK(partition.unregister_entity(1));
    CHECK(partition.live_bucket_count() == 1u);
    CHECK(partition.registered_entity_count() == 1);

    // The surviving entity is still found exactly once, so closing the hole did
    // not corrupt the other bucket's table entry.
    AABB whole{};
    whole.min = Vec3(-200.0f, -200.0f, -10.0f);
    whole.max = Vec3(200.0f, 200.0f, 10.0f);
    const std::vector<Partition::EntityId> after_one = partition.query(whole);
    CHECK(after_one.size() == 1);
    CHECK(after_one.front() == 2);
    AABB only_a{};
    only_a.min = Vec3(-60.0f, -60.0f, -10.0f);
    only_a.max = Vec3(-30.0f, -30.0f, 10.0f);
    CHECK(partition.query(only_a).empty());

    // Removing the last entity leaves no bucket at all.
    CHECK(partition.unregister_entity(2));
    CHECK(partition.live_bucket_count() == 0u);
    CHECK(partition.registered_entity_count() == 0);
    CHECK(partition.query(whole).empty());
    // A second removal is still a clean no-op, and it does not resurrect a bucket.
    CHECK(!partition.unregister_entity(2));
    CHECK(partition.live_bucket_count() == 0u);

    // Re-registering into the same cells rebuilds the buckets, so the drop was
    // a removal and not a corruption.
    REQUIRE(partition.register_entity(1, a));
    REQUIRE(partition.register_entity(2, b));
    CHECK(partition.live_bucket_count() == 2u);
    const std::vector<Partition::EntityId> again = partition.query(whole);
    CHECK(again.size() == 2);
}

// A bucket shared by two entities survives one of them leaving: the drop rule must
// fire on the LAST entity, not the first, or a live cell would lose its index.
TEST_CASE(partition_shared_bucket_survives_until_the_last_entity_leaves) {
    Partition partition;
    REQUIRE(partition.create(make_desc("shared")));
    AABB near{};
    near.min = Vec3(10.0f, 10.0f, 0.0f);
    near.max = Vec3(20.0f, 20.0f, 5.0f);
    AABB overlapping = near;
    overlapping.min = Vec3(12.0f, 12.0f, 0.0f);
    overlapping.max = Vec3(22.0f, 22.0f, 5.0f);
    REQUIRE(partition.register_entity(1, near));
    REQUIRE(partition.register_entity(2, overlapping));
    // Both bounds sit in one base cell, so the two entities share the bucket.
    CHECK(partition.live_bucket_count() == 1u);

    CHECK(partition.unregister_entity(1));
    CHECK(partition.live_bucket_count() == 1u);  // the survivor still holds it
    AABB whole{};
    whole.min = Vec3(-200.0f, -200.0f, -10.0f);
    whole.max = Vec3(200.0f, 200.0f, 10.0f);
    const std::vector<Partition::EntityId> after = partition.query(whole);
    CHECK(after.size() == 1);
    CHECK(after.front() == 2);

    CHECK(partition.unregister_entity(2));
    CHECK(partition.live_bucket_count() == 0u);
    CHECK(partition.query(whole).empty());
}
