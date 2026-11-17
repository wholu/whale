#include "whale/editor/Picking.h"
#include "whale/math/AABB.h"
#include "whale/math/Transform.h"
#include "whale/scene/Components.h"
#include "whale/scene/Registry.h"
#include "whale/scene/Scene.h"
#include "test_framework.h"

#include <cmath>
#include <optional>

using namespace whale;
using namespace whale::editor;

namespace {

Entity make_box(Scene& scene, const Vec3& position) {
    const Entity entity = scene.create_with_transform();
    scene.transforms().set_local(entity, position, Quat::identity(), Vec3::one());
    return entity;
}

AABB unit_bounds(Entity entity, const Scene& scene) {
    const Mat4 world = scene.transforms().world_matrix(entity);
    return world_pick_bounds(AABB::from_center_extents(Vec3::zero(), {0.5f, 0.5f, 0.5f}), world);
}

Entity make_scaled_box(Scene& scene, const Vec3& position, const Vec3& scale) {
    const Entity entity = scene.create_with_transform();
    scene.transforms().set_local(entity, position, Quat::identity(), scale);
    return entity;
}

// The detailed-pick gate is process-wide. Restore its previous value on scope exit so
// no case can leak an opt-in into a later case in this translation unit.
class ScopedDetailedPick final {
public:
    explicit ScopedDetailedPick(bool enabled) noexcept : previous_(detailed_pick_enabled()) {
        set_detailed_pick_enabled(enabled);
    }
    ~ScopedDetailedPick() { set_detailed_pick_enabled(previous_); }
    ScopedDetailedPick(const ScopedDetailedPick&) = delete;
    ScopedDetailedPick& operator=(const ScopedDetailedPick&) = delete;

private:
    bool previous_ = false;
};

} // namespace

TEST_CASE(picking_ray_aabb_hits_and_misses) {
    const Ray ray = make_ray({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, -1.0f});
    const AABB box = AABB::from_center_extents({0.0f, 0.0f, 2.0f}, {0.5f, 0.5f, 0.5f});
    const std::optional<f32> hit = intersect_ray_aabb(ray, box);
    REQUIRE(hit.has_value());
    CHECK_NEAR(*hit, 2.5f, 1.0e-4f);

    CHECK(!intersect_ray_aabb(ray, AABB::from_center_extents({3.0f, 0.0f, 2.0f}, {0.5f, 0.5f, 0.5f}))
               .has_value());
    CHECK(!intersect_ray_aabb(ray, AABB::from_center_extents({0.0f, 0.0f, 12.0f}, {0.5f, 0.5f, 0.5f}))
               .has_value());
    CHECK(!intersect_ray_aabb(ray, AABB{}).has_value());

    // A ray that starts inside reports t = 0, so containing volumes never win against
    // a real surface in front of them.
    const Ray inside = make_ray({0.0f, 0.0f, 2.0f}, {0.0f, 0.0f, 1.0f});
    const std::optional<f32> inside_hit = intersect_ray_aabb(inside, box);
    REQUIRE(inside_hit.has_value());
    CHECK_NEAR(*inside_hit, 0.0f, 1.0e-4f);

    // Axis-parallel rays exercise the zero-direction branch.
    const Ray along_x = make_ray({-5.0f, 0.0f, 2.0f}, {1.0f, 0.0f, 0.0f});
    const std::optional<f32> x_hit = intersect_ray_aabb(along_x, box);
    REQUIRE(x_hit.has_value());
    CHECK_NEAR(*x_hit, 4.5f, 1.0e-4f);
}

TEST_CASE(picking_nearest_entity_wins) {
    Scene scene;
    const Entity far_entity = make_box(scene, {0.0f, 0.0f, 0.0f});
    const Entity near_entity = make_box(scene, {0.0f, 0.0f, 3.0f});
    (void)far_entity;
    scene.transforms().resolve_all();

    const Ray ray = make_ray({0.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f});
    const auto bounds_for = [&scene](Entity entity) { return unit_bounds(entity, scene); };
    const PickHit hit = pick_nearest(scene.registry(), ray, bounds_for);
    REQUIRE(hit.hit());
    CHECK(hit.entity == near_entity);
    CHECK_NEAR(hit.distance, 6.5f, 1.0e-4f);

    const Ray miss = make_ray({5.0f, 5.0f, 10.0f}, {0.0f, 0.0f, -1.0f});
    CHECK(!pick_nearest(scene.registry(), miss, bounds_for).hit());

    // max_distance filters hits behind the requested range.
    CHECK(!pick_nearest(scene.registry(), ray, bounds_for, 5.0f).hit());
}

TEST_CASE(picking_skips_entities_without_bounds) {
    Scene scene;
    const Entity transform_only = make_box(scene, {0.0f, 0.0f, 2.0f});
    const Entity boxed = make_box(scene, {0.0f, 0.0f, 4.0f});
    scene.transforms().resolve_all();

    const Ray ray = make_ray({0.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f});
    const auto bounds_for = [&scene, transform_only](Entity entity) {
        if (entity == transform_only) {
            return AABB{};
        }
        return unit_bounds(entity, scene);
    };
    const PickHit hit = pick_nearest(scene.registry(), ray, bounds_for);
    REQUIRE(hit.hit());
    CHECK(hit.entity == boxed);
    CHECK_NEAR(hit.distance, 5.5f, 1.0e-4f);

    // Gizmo handles are not entities, so they cannot appear in this query at all.
    const Ray beside = make_ray({0.6f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f});
    CHECK(!pick_nearest(scene.registry(), beside, bounds_for).hit());
}

TEST_CASE(picking_world_bounds_and_framing) {
    const Mat4 world = Mat4::translation({4.0f, 1.0f, -2.0f}) * Mat4::scale({2.0f, 2.0f, 2.0f});
    const AABB bounds =
        world_pick_bounds(AABB::from_center_extents(Vec3::zero(), {0.5f, 0.5f, 0.5f}), world);
    CHECK_NEAR(bounds.center().x, 4.0f, 1.0e-4f);
    CHECK_NEAR(bounds.center().y, 1.0f, 1.0e-4f);
    CHECK_NEAR(bounds.extents().x, 1.0f, 1.0e-4f);

    // Invalid mesh bounds fall back to a unit box.
    const AABB fallback = world_pick_bounds(AABB{}, Mat4::identity());
    REQUIRE(fallback.is_valid());
    CHECK_NEAR(fallback.extents().x, 0.5f, 1.0e-4f);

    const AABB target = AABB::from_min_max({0.0f, 0.0f, 0.0f}, {2.0f, 2.0f, 2.0f});
    const FrameRequest frame = frame_bounds(target, radians(60.0f));
    CHECK_NEAR(frame.target.x, 1.0f, 1.0e-4f);
    const f32 radius = length(target.extents());
    CHECK_NEAR(frame.distance, frame_distance(radius, radians(60.0f)), 1.0e-4f);
    CHECK(frame.distance > radius);

    // A tiny bounding radius is clamped so framing never lands inside the entity.
    CHECK_NEAR(frame_distance(0.0f, radians(60.0f)), frame_distance(0.25f, radians(60.0f)),
               1.0e-4f);
}

// for this block: (TraceWorld returns
// actor/component/location/normal and accepts actors to ignore),
// Whale has no Actor/Component split, so the ignore set
// is entity ids. The gate defaults OFF; every case below restores it on scope exit.

TEST_CASE(picking_detailed_gate_off_parity_and_hole) {
    ScopedDetailedPick gate(false);
    Scene scene;
    const Entity near_box = make_box(scene, {0.0f, 0.0f, 3.0f});
    scene.transforms().resolve_all();
    const auto bounds_for = [&scene](Entity entity) { return unit_bounds(entity, scene); };
    const Ray ray = make_ray({0.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f});

    // Gate OFF keeps the documented legacy semantics byte-for-byte.
    const PickHit parity = pick_nearest(scene.registry(), ray, bounds_for);
    REQUIRE(parity.hit());
    CHECK(parity.entity == near_box);
    CHECK_NEAR(parity.distance, 6.5f, 1.0e-4f);

    // Documented hole: a container enclosing the camera wins at t = 0, so the
    // real surface ahead never gets a chance. The additive fields stay unset.
    make_scaled_box(scene, {0.0f, 0.0f, 10.0f}, {4.0f, 4.0f, 4.0f});
    scene.transforms().resolve_all();
    const PickHit hole = pick_nearest(scene.registry(), ray, bounds_for);
    REQUIRE(hole.hit());
    CHECK_NEAR(hole.distance, 0.0f, 1.0e-4f);
    CHECK(length(hole.point) < 1.0e-6f);
    CHECK(length(hole.normal) < 1.0e-6f);
}

TEST_CASE(picking_detailed_demotes_containing_volume) {
    ScopedDetailedPick gate(true);
    Scene scene;
    const Entity target = make_box(scene, {0.0f, 0.0f, 3.0f});
    // Exit at t = 20, behind the target entry at t = 6.5, so the real surface wins.
    make_scaled_box(scene, {0.0f, 0.0f, 10.0f}, {40.0f, 40.0f, 40.0f});
    scene.transforms().resolve_all();
    const auto bounds_for = [&scene](Entity entity) { return unit_bounds(entity, scene); };
    const Ray ray = make_ray({0.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f});

    const PickHit hit = pick_nearest_detailed(scene.registry(), ray, bounds_for, {});
    REQUIRE(hit.hit());
    CHECK(hit.entity == target);
    CHECK(hit.distance > 0.0f);
    CHECK_NEAR(hit.distance, 6.5f, 1.0e-4f);
    CHECK_NEAR(hit.point.x, 0.0f, 1.0e-4f);
    CHECK_NEAR(hit.point.y, 0.0f, 1.0e-4f);
    CHECK_NEAR(hit.point.z, 3.5f, 1.0e-4f); // on the target box surface
    CHECK_NEAR(hit.normal.z, 1.0f, 1.0e-4f);
    CHECK(dot(hit.normal, ray.direction) < 0.0f);
    CHECK(hit.containing_volume_demotions() >= 1);
}

TEST_CASE(picking_detailed_ignore_set) {
    ScopedDetailedPick gate(true);
    Scene scene;
    const Entity target = make_box(scene, {0.0f, 0.0f, 3.0f});
    const Entity helper = make_box(scene, {0.0f, 0.0f, 7.0f}); // entry at t = 2.5
    scene.transforms().resolve_all();
    const auto bounds_for = [&scene](Entity entity) { return unit_bounds(entity, scene); };
    const Ray ray = make_ray({0.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f});

    const Entity ignore[] = {helper};
    const PickHit filtered = pick_nearest_detailed(scene.registry(), ray, bounds_for, ignore);
    REQUIRE(filtered.hit());
    CHECK(filtered.entity == target);
    CHECK(filtered.ignored_hits() >= 1);

    // An empty ignore list still selects the nearer helper.
    const PickHit unfiltered = pick_nearest_detailed(scene.registry(), ray, bounds_for, {});
    REQUIRE(unfiltered.hit());
    CHECK(unfiltered.entity == helper);
}

TEST_CASE(picking_detailed_hit_point_and_normal) {
    ScopedDetailedPick gate(true);
    Scene scene;
    make_box(scene, {0.0f, 0.0f, 0.0f}); // top at z = 0.5, sides at x = +-0.5
    scene.transforms().resolve_all();
    const auto bounds_for = [&scene](Entity entity) { return unit_bounds(entity, scene); };

    const Ray down = make_ray({0.0f, 0.0f, 5.0f}, {0.0f, 0.0f, -1.0f});
    const PickHit top = pick_nearest_detailed(scene.registry(), down, bounds_for, {});
    REQUIRE(top.hit());
    CHECK_NEAR(top.point.z, 0.5f, 1.0e-4f);
    CHECK_NEAR(top.normal.z, 1.0f, 1.0e-4f);
    CHECK_NEAR(top.distance, 4.5f, 1.0e-4f); // origin.z - point.z

    const Ray from_left = make_ray({-5.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f});
    const PickHit left = pick_nearest_detailed(scene.registry(), from_left, bounds_for, {});
    REQUIRE(left.hit());
    CHECK_NEAR(left.point.x, -0.5f, 1.0e-4f);
    CHECK_NEAR(left.normal.x, -1.0f, 1.0e-4f);

    const Ray from_right = make_ray({5.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f});
    const PickHit right = pick_nearest_detailed(scene.registry(), from_right, bounds_for, {});
    REQUIRE(right.hit());
    CHECK_NEAR(right.point.x, 0.5f, 1.0e-4f);
    CHECK_NEAR(right.normal.x, 1.0f, 1.0e-4f);
}

TEST_CASE(picking_detailed_miss_and_max_distance) {
    ScopedDetailedPick gate(true);
    Scene scene;
    make_box(scene, {0.0f, 0.0f, 3.0f});
    scene.transforms().resolve_all();
    const auto bounds_for = [&scene](Entity entity) { return unit_bounds(entity, scene); };

    const Ray miss = make_ray({5.0f, 5.0f, 10.0f}, {0.0f, 0.0f, -1.0f});
    const PickHit empty = pick_nearest_detailed(scene.registry(), miss, bounds_for, {});
    CHECK(!empty.hit());
    CHECK_NEAR(empty.distance, 0.0f, 1.0e-4f);
    CHECK(length(empty.point) < 1.0e-6f);
    CHECK(length(empty.normal) < 1.0e-6f);
    CHECK(empty.containing_volume_demotions() == 0);
    CHECK(empty.ignored_hits() == 0);

    // The target is at t = 6.5; a 5.0 max distance filters it without diagnostics.
    const Ray ray = make_ray({0.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f});
    const PickHit too_far = pick_nearest_detailed(scene.registry(), ray, bounds_for, {}, 5.0f);
    CHECK(!too_far.hit());
    CHECK_NEAR(too_far.distance, 0.0f, 1.0e-4f);
    CHECK(too_far.containing_volume_demotions() == 0);
    CHECK(too_far.ignored_hits() == 0);
}

TEST_CASE(picking_detailed_legacy_parity_when_gate_on) {
    Scene scene;
    make_box(scene, {0.0f, 0.0f, 3.0f});
    make_box(scene, {2.0f, 0.0f, -1.0f});
    make_box(scene, {-2.0f, 1.0f, 1.0f});
    scene.transforms().resolve_all();
    const auto bounds_for = [&scene](Entity entity) { return unit_bounds(entity, scene); };

    const Ray rays[] = {
        make_ray({0.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f}),
        make_ray({2.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f}),
        make_ray({-2.0f, 1.0f, 10.0f}, {0.0f, 0.0f, -1.0f}),
        make_ray({5.0f, 5.0f, 10.0f}, {0.0f, 0.0f, -1.0f}),
    };
    for (const Ray& ray : rays) {
        PickHit legacy;
        {
            ScopedDetailedPick gate(false);
            legacy = pick_nearest(scene.registry(), ray, bounds_for);
        }
        PickHit detailed;
        {
            ScopedDetailedPick gate(true);
            detailed = pick_nearest_detailed(scene.registry(), ray, bounds_for, {});
        }
        CHECK(detailed.entity == legacy.entity);
        CHECK_NEAR(detailed.distance, legacy.distance, 1.0e-4f);
    }
}
