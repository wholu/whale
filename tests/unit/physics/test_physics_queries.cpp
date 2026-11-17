#include "physics_test_utils.h"

#include "whale/physics/PhysicsWorld.h"

#include <cmath>

using namespace whale;
using namespace whale::physics;
using namespace physics_test;

namespace {

struct QueryScene {
    std::unique_ptr<PhysicsWorld> world;
    BodyHandle floor;
    BodyHandle box;

    QueryScene() {
        world = make_world();
        floor = add_box(*world, Vec3{10.0f, 0.5f, 10.0f}, Vec3{0.0f, -0.5f, 0.0f}, MotionType::Static,
                        Layer::Static, make_user(1));
        box = add_box(*world, Vec3{0.5f, 0.5f, 0.5f}, Vec3{0.0f, 1.0f, 0.0f}, MotionType::Static,
                      Layer::Static, make_user(50));
        world->step(1.0f / 60.0f);
        world->optimize_broadphase();
    }
};

} // namespace

TEST_CASE(physics_raycast_hit_miss_and_filters) {
    QueryScene scene;
    REQUIRE(scene.world != nullptr);

    RayHit hit;
    CHECK(scene.world->raycast(Vec3{0.0f, 5.0f, 0.0f}, Vec3{0.0f, -1.0f, 0.0f}, 10.0f, {}, hit));
    CHECK(hit.user_data == make_user(50));
    CHECK_NEAR(hit.point.y, 1.5f, 0.01f);
    CHECK_NEAR(hit.normal.y, 1.0f, 0.01f);
    CHECK(hit.fraction > 0.3f && hit.fraction < 0.4f);

    CHECK(!scene.world->raycast(Vec3{0.0f, 5.0f, 0.0f}, Vec3{0.0f, 1.0f, 0.0f}, 10.0f, {}, hit));

    QueryFilter dynamic_only;
    dynamic_only.mask = LayerMask::of(Layer::Dynamic);
    CHECK(!scene.world->raycast(Vec3{0.0f, 5.0f, 0.0f}, Vec3{0.0f, -1.0f, 0.0f}, 10.0f,
                                dynamic_only, hit));

    QueryFilter ignore_box;
    ignore_box.ignore_user_data = make_user(50);
    CHECK(scene.world->raycast(Vec3{0.0f, 5.0f, 0.0f}, Vec3{0.0f, -1.0f, 0.0f}, 10.0f, ignore_box,
                               hit));
    CHECK(hit.user_data == make_user(1));
    CHECK_NEAR(hit.point.y, 0.0f, 0.01f);

    CHECK(!scene.world->raycast(Vec3{5.0f, 5.0f, 5.0f}, Vec3{1.0f, 0.0f, 0.0f}, 1.0f, {}, hit));
}

TEST_CASE(physics_sweep_hits_and_respects_ignore) {
    QueryScene scene;
    REQUIRE(scene.world != nullptr);

    const ShapeDesc sphere = ShapeDesc::sphere(0.2f);
    SweepHit hit;
    CHECK(scene.world->sweep(sphere, Vec3{0.0f, 5.0f, 0.0f}, Quat::identity(), Vec3{0.0f, -1.0f, 0.0f},
                             10.0f, {}, hit));
    CHECK(hit.user_data == make_user(50));
    CHECK_NEAR(hit.point.y, 1.5f, 0.03f);
    CHECK_NEAR(hit.normal.y, 1.0f, 0.05f);

    QueryFilter filter;
    filter.ignore_user_data = make_user(50);
    CHECK(scene.world->sweep(sphere, Vec3{0.0f, 5.0f, 0.0f}, Quat::identity(),
                             Vec3{0.0f, -1.0f, 0.0f}, 10.0f, filter, hit));
    CHECK(hit.user_data == make_user(1));

    CHECK(!scene.world->sweep(sphere, Vec3{5.0f, 5.0f, 5.0f}, Quat::identity(),
                              Vec3{1.0f, 0.0f, 0.0f}, 1.0f, {}, hit));
}

TEST_CASE(physics_overlap_is_sorted_and_filters_sensors) {
    auto world = make_world();
    REQUIRE(world != nullptr);

    add_box(*world, Vec3{10.0f, 0.5f, 10.0f}, Vec3{0.0f, -0.5f, 0.0f}, MotionType::Static, Layer::Static,
            make_user(1));
    add_box(*world, Vec3{0.4f, 0.4f, 0.4f}, Vec3{-2.0f, 0.4f, 0.0f}, MotionType::Static, Layer::Static,
            make_user(61));
    add_box(*world, Vec3{0.4f, 0.4f, 0.4f}, Vec3{2.0f, 0.4f, 0.0f}, MotionType::Static, Layer::Static,
            make_user(63));
    add_box(*world, Vec3{0.4f, 0.4f, 0.4f}, Vec3{0.0f, 0.4f, 0.0f}, MotionType::Static, Layer::Static,
            make_user(62));
    add_box(*world, Vec3{0.5f, 0.5f, 0.5f}, Vec3{5.0f, 0.5f, 0.0f}, MotionType::Static, Layer::Sensor,
            make_user(70), true);

    world->step(1.0f / 60.0f);

    QueryFilter filter;
    filter.mask = LayerMask::of(Layer::Static);
    filter.ignore_user_data = make_user(1);
    Array<OverlapHit> hits = world->overlap(ShapeDesc::sphere(4.0f), Vec3{0.0f, 0.5f, 0.0f}, Quat::identity(),
                                            filter);
    REQUIRE(hits.size() == 3);
    CHECK(hits[0].user_data == make_user(61));
    CHECK(hits[1].user_data == make_user(62));
    CHECK(hits[2].user_data == make_user(63));

    QueryFilter all;
    all.mask = LayerMask::all();
    all.ignore_user_data = make_user(1);
    hits = world->overlap(ShapeDesc::sphere(7.0f), Vec3{0.0f, 0.5f, 0.0f}, Quat::identity(), all);
    bool has_sensor = false;
    for (const OverlapHit& hit : hits) {
        if (hit.user_data == make_user(70)) {
            has_sensor = true;
        }
    }
    CHECK(!has_sensor);

    all.include_sensors = true;
    hits = world->overlap(ShapeDesc::sphere(7.0f), Vec3{0.0f, 0.5f, 0.0f}, Quat::identity(), all);
    has_sensor = false;
    for (const OverlapHit& hit : hits) {
        if (hit.user_data == make_user(70)) {
            has_sensor = true;
        }
    }
    CHECK(has_sensor);
}

TEST_CASE(physics_overlap_keeps_bodies_with_default_user_data) {
    auto world = make_world();
    REQUIRE(world != nullptr);

 // Both bodies use the default user data (0). Deduplicating by user data
 // collapsed them into a single hit.
    add_box(*world, Vec3{0.4f, 0.4f, 0.4f}, Vec3{-1.0f, 0.4f, 0.0f}, MotionType::Static, Layer::Static, 0);
    add_box(*world, Vec3{0.4f, 0.4f, 0.4f}, Vec3{1.0f, 0.4f, 0.0f}, MotionType::Static, Layer::Static, 0);
    world->step(1.0f / 60.0f);

    const Array<OverlapHit> hits =
        world->overlap(ShapeDesc::sphere(3.0f), Vec3{0.0f, 0.4f, 0.0f}, Quat::identity(), {});
    REQUIRE(hits.size() == 2u);
    CHECK(hits[0].user_data == 0u);
    CHECK(hits[1].user_data == 0u);
    CHECK(hits[0].contact_point.x < hits[1].contact_point.x);
}

TEST_CASE(physics_overlap_deduplicates_mesh_triangles) {
    auto world = make_world();
    REQUIRE(world != nullptr);

    const Vec3 vertices[] = {{-1.0f, 0.0f, -1.0f}, {-1.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 1.0f}, {1.0f, 0.0f, -1.0f}};
    const u32 indices[] = {0, 1, 2, 0, 2, 3};
    const u64 mesh_id = world->register_mesh(vertices, 4, indices, 2);
    REQUIRE(mesh_id != 0);
    add_box(*world, Vec3{0.1f, 0.1f, 0.1f}, Vec3{0.0f, 0.5f, 0.0f}, MotionType::Static, Layer::Static,
            make_user(1));

    BodyDesc mesh;
    mesh.shape = ShapeDesc::mesh(mesh_id);
    mesh.motion = MotionType::Static;
    mesh.layer = Layer::Static;
    mesh.user_data = make_user(80);
    REQUIRE(world->create_body(mesh).valid());
    world->step(1.0f / 60.0f);

    const Array<OverlapHit> hits =
        world->overlap(ShapeDesc::sphere(3.0f), Vec3{0.0f, 0.0f, 0.0f}, Quat::identity(), {});
    int mesh_hits = 0;
    for (const OverlapHit& hit : hits) {
        if (hit.user_data == make_user(80)) {
            ++mesh_hits;
        }
    }
    CHECK(mesh_hits == 1);
}

// --- Query transform scale --------------
//
// the reference's rigid-body shape queries used to ignore the scale of the query transform, so a
// query for a collider whose owner had been resized since the shape was built answered
// for the old size. Whale's queries take the query transform's scale and build the
// query shape at it, with the same rules as a body's own scale: extents multiplied by
// the scale, and radii/heights by the largest component.
TEST_CASE(physics_query_scale_moves_the_overlap_boundary) {
    QueryScene scene;
    REQUIRE(scene.world != nullptr);

    QueryFilter filter;
    filter.mask = LayerMask::of(Layer::Static);
    filter.ignore_user_data = make_user(1);

 // The box at the origin has half extents 0.5, so its surface sits at x = 0.5.
    const ShapeDesc small = ShapeDesc::box(Vec3{0.5f, 0.5f, 0.5f});

 // A query sphere just past the small box misses it; the same query scaled up in X
 // reaches it.
    const Array<OverlapHit> unscaled =
        scene.world->overlap(small, Vec3{1.2f, 1.0f, 0.0f}, Quat::identity(), filter);
    CHECK(unscaled.empty());

    const Array<OverlapHit> scaled =
        scene.world->overlap(small, Vec3{1.2f, 1.0f, 0.0f}, Quat::identity(), filter,
                             Vec3{3.0f, 1.0f, 1.0f});
    REQUIRE(scaled.size() == 1);
    CHECK(scaled[0].user_data == make_user(50));

 // The scaled answer is not the scaled shape's own answer: handing in the
 // pre-scaled extents must give the same set, so the scale is honoured rather than
 // silently reshaping the query.
    const ShapeDesc large = ShapeDesc::box(Vec3{1.5f, 0.5f, 0.5f});
    const Array<OverlapHit> pre_scaled =
        scene.world->overlap(large, Vec3{1.2f, 1.0f, 0.0f}, Quat::identity(), filter);
    REQUIRE(pre_scaled.size() == 1);
    CHECK(pre_scaled[0].user_data == make_user(50));
    CHECK_NEAR(scaled[0].contact_point.y, pre_scaled[0].contact_point.y, 1.0e-4);
    CHECK_NEAR(scaled[0].contact_point.x, pre_scaled[0].contact_point.x, 1.0e-4);

 // Uniform one is the documented default: identical to passing nothing.
    const Array<OverlapHit> unity =
        scene.world->overlap(small, Vec3{1.2f, 1.0f, 0.0f}, Quat::identity(), filter, Vec3::one());
    CHECK(unity.empty());
}

TEST_CASE(physics_query_scale_is_sanitized_not_honoured_blindly) {
    QueryScene scene;
    REQUIRE(scene.world != nullptr);

    QueryFilter filter;
    filter.mask = LayerMask::of(Layer::Static);
    filter.ignore_user_data = make_user(1);
    const ShapeDesc small = ShapeDesc::box(Vec3{0.5f, 0.5f, 0.5f});

 // A degenerate or non-finite component is refused for that axis, so the query is
 // the unscaled one rather than a zero-volume shape that cannot hit anything.
    const Array<OverlapHit> zero =
        scene.world->overlap(small, Vec3{1.2f, 1.0f, 0.0f}, Quat::identity(), filter,
                             Vec3{0.0f, 1.0f, 1.0f});
    CHECK(zero.empty());

    const Array<OverlapHit> negative =
        scene.world->overlap(small, Vec3{1.2f, 1.0f, 0.0f}, Quat::identity(), filter,
                             Vec3{-2.0f, 1.0f, 1.0f});
    CHECK(negative.empty());

    const Array<OverlapHit> nan =
        scene.world->overlap(small, Vec3{1.2f, 1.0f, 0.0f}, Quat::identity(), filter,
                             Vec3{std::numeric_limits<float>::quiet_NaN(), 1.0f, 1.0f});
    CHECK(nan.empty());

 // A bad component on one axis does not poison the others: a query scaled up in X
 // still reaches the box even when its Z scale is non-finite.
    const Array<OverlapHit> partial =
        scene.world->overlap(small, Vec3{1.2f, 1.0f, 0.0f}, Quat::identity(), filter,
                             Vec3{3.0f, 1.0f, std::numeric_limits<float>::infinity()});
    REQUIRE(partial.size() == 1);
    CHECK(partial[0].user_data == make_user(50));
}

TEST_CASE(physics_sweep_scale_moves_the_contact_distance) {
    QueryScene scene;
    REQUIRE(scene.world != nullptr);

 // A sphere sweeping sideways past the box: unscaled it passes entirely above the
 // box's top face (y = 1.5) and finds nothing.
    const ShapeDesc sphere = ShapeDesc::sphere(0.1f);
    const Vec3 start{-3.0f, 1.72f, 0.0f};
    const Vec3 direction{1.0f, 0.0f, 0.0f};

    SweepHit unscaled;
    CHECK(!scene.world->sweep(sphere, start, Quat::identity(), direction, 10.0f, {}, unscaled));

 // Scaled up in Y the same sweep reaches the box, and the contact lands on its side
 // face. queries had to honour exactly this scale.
    SweepHit scaled;
    REQUIRE(scene.world->sweep(sphere, start, Quat::identity(), direction, 10.0f, {}, scaled,
                               Vec3(1.0f, 3.0f, 1.0f)));
    CHECK(scaled.user_data == make_user(50));
    CHECK_NEAR(scaled.point.x, -0.5f, 1.0e-3);

 // The default one is the unscaled answer.
    SweepHit unity;
    CHECK(!scene.world->sweep(sphere, start, Quat::identity(), direction, 10.0f, {}, unity,
                              Vec3::one()));

 // A degenerate scale is refused, so it stays a miss rather than querying a
 // zero-volume shape.
    SweepHit degenerate;
    CHECK(!scene.world->sweep(sphere, start, Quat::identity(), direction, 10.0f, {}, degenerate,
                              Vec3::zero()));
}
