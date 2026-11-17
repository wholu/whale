#include "test_framework.h"
#include "whale/animation/ControlRig.h"
#include "whale/animation/FootGround.h"
#include "whale/animation/FootPlacement.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

using namespace whale;
using namespace whale::anim;

// The opt-in, box-expanding slab test declared in FootGround.cpp. The internal
// seven-argument ray_box is not visible across this TU, so both the zero and
// the computed-padding cases go through this overload.
namespace whale::anim {
[[nodiscard]] bool ray_box(const Vec3& origin, const Vec3& direction, const Vec3& center,
                           const Vec3& half_extents, f32 max_distance, f32& out_t, Vec3& out_normal,
                           f32 padding);
} // namespace whale::anim

namespace {

enum HumanoidBone : BoneIndex {
    kRoot = 0,
    kPelvis,
    kSpine,
    kThighL,
    kCalfL,
    kFootL,
    kThighR,
    kCalfR,
    kFootR,
    kBoneCount,
};

const char* const kBoneNames[kBoneCount] = {
    "root", "pelvis", "spine", "thigh_l", "calf_l", "foot_l", "thigh_r", "calf_r", "foot_r",
};

Skeleton make_humanoid() {
    std::vector<BoneDesc> descs(kBoneCount);
    const auto add = [&](BoneIndex index, BoneIndex parent, const Vec3& local) {
        descs[index].name = kBoneNames[index];
        descs[index].name_hash = hash_name(kBoneNames[index]);
        descs[index].parent = parent;
        descs[index].bind_local.position = local;
    };
    add(kRoot, kInvalidBone, {0.0f, 0.0f, 0.0f});
    add(kPelvis, kRoot, {0.0f, 1.0f, 0.0f});
    add(kSpine, kPelvis, {0.0f, 0.2f, 0.0f});
    add(kThighL, kPelvis, {0.1f, -0.1f, 0.0f});
    add(kCalfL, kThighL, {0.0f, -0.45f, 0.0f});
    add(kFootL, kCalfL, {0.0f, -0.45f, 0.0f});
    add(kThighR, kPelvis, {-0.1f, -0.1f, 0.0f});
    add(kCalfR, kThighR, {0.0f, -0.45f, 0.0f});
    add(kFootR, kCalfR, {0.0f, -0.45f, 0.0f});
    Skeleton skeleton;
    CHECK(skeleton.build(descs));
    return skeleton;
}

Pose bind_pose(const Skeleton& skeleton) {
    Pose pose;
    pose.reset_to_bind(skeleton);
    return pose;
}

Vec3 foot_position(const Pose& pose, const Skeleton& skeleton, BoneIndex foot) {
    return rig_global_position(pose, skeleton, foot);
}

// Global rotation of one bone, extracted from the composed matrix.
Quat global_rotation(const Pose& pose, const Skeleton& skeleton, BoneIndex bone) {
    const Mat4 matrix = rig_global_matrix(pose, skeleton, bone);
    const f32 trace = matrix.m[0] + matrix.m[5] + matrix.m[10];
    Quat result = Quat::identity();
    if (trace > 0.0f) {
        const f32 scale = std::sqrt(trace + 1.0f) * 2.0f;
        result.w = 0.25f * scale;
        result.x = (matrix.m[6] - matrix.m[9]) / scale;
        result.y = (matrix.m[8] - matrix.m[2]) / scale;
        result.z = (matrix.m[1] - matrix.m[4]) / scale;
    } else if (matrix.m[0] > matrix.m[5] && matrix.m[0] > matrix.m[10]) {
        const f32 scale = std::sqrt(1.0f + matrix.m[0] - matrix.m[5] - matrix.m[10]) * 2.0f;
        result.w = (matrix.m[6] - matrix.m[9]) / scale;
        result.x = 0.25f * scale;
        result.y = (matrix.m[4] + matrix.m[1]) / scale;
        result.z = (matrix.m[8] - matrix.m[2]) / scale;
    } else if (matrix.m[5] > matrix.m[10]) {
        const f32 scale = std::sqrt(1.0f + matrix.m[5] - matrix.m[0] - matrix.m[10]) * 2.0f;
        result.w = (matrix.m[8] - matrix.m[2]) / scale;
        result.x = (matrix.m[4] + matrix.m[1]) / scale;
        result.y = 0.25f * scale;
        result.z = (matrix.m[6] - matrix.m[9]) / scale;
    } else {
        const f32 scale = std::sqrt(1.0f + matrix.m[10] - matrix.m[0] - matrix.m[5]) * 2.0f;
        result.w = (matrix.m[1] - matrix.m[4]) / scale;
        result.x = (matrix.m[8] - matrix.m[2]) / scale;
        result.y = (matrix.m[5] + matrix.m[9]) / scale;
        result.z = 0.25f * scale;
    }
    return result.normalized();
}

// A ground query backed by the analytic field.
FootGroundQuery make_query(const FootGroundField& field, u32 mask = 0xFFFFFFFFu) {
    FootGroundQuery query;
    query.user = &field;
    query.trace = &FootGroundField::trace_field;
    query.collision_mask = mask;
    query.trace_distance = 1.0f;
    query.max_slope_degrees = 55.0f;
    return query;
}

// Local mirror,
// inspected).
f32 foot_padding_floor(const Vec3& origin, const Vec3& center, const Vec3& extents, f32 tolerance) {
    const f32 max_abs_origin =
        std::max(std::fabs(origin.x), std::max(std::fabs(origin.y), std::fabs(origin.z)));
    const f32 max_box_coord =
        std::max(std::fabs(center.x) + extents.x,
                 std::max(std::fabs(center.y) + extents.y, std::fabs(center.z) + extents.z));
    const f32 floor = 16.0f * std::numeric_limits<f32>::epsilon() * (max_abs_origin + max_box_coord);
    return std::max(std::max(tolerance, 0.0f), floor);
}

} // namespace

TEST_CASE(anim_foot_ground_field_traces_spheres_boxes_and_planes) {
    FootGroundField field;
 // The far sphere is added first: the closest hit must still win.
    REQUIRE(field.add_sphere(Vec3{0.0f, -1.0f, 0.0f}, 0.2f, 0x1u));
    REQUIRE(field.add_sphere(Vec3{0.0f, 0.0f, 0.0f}, 0.5f, 0x1u));
    REQUIRE(field.add_box(Vec3{3.0f, 0.0f, 0.0f}, Vec3{0.5f, 0.5f, 0.5f}, 0x1u));
    CHECK(field.primitive_count() == 3);

 // The sphere is hit from above; the normal points away from the center.
    FootGroundSample sample;
    REQUIRE(field.trace(Vec3{0.0f, 2.0f, 0.0f}, -Vec3::unit_y(), 4.0f, 0x1u, sample));
    CHECK(sample.hit);
    CHECK_NEAR(sample.point.y, 0.5f, 1.0e-4f);
    CHECK_NEAR(sample.normal.y, 1.0f, 1.0e-4f);

 // A miss outside every primitive stays a miss.
    CHECK(!field.trace(Vec3{2.0f, 2.0f, 0.0f}, -Vec3::unit_y(), 4.0f, 0x1u, sample));
    CHECK(!sample.hit);

 // The box reports the entry face.
    REQUIRE(field.trace(Vec3{3.0f, 2.0f, 0.0f}, -Vec3::unit_y(), 4.0f, 0x1u, sample));
    CHECK_NEAR(sample.point.y, 0.5f, 1.0e-4f);
    CHECK_NEAR(sample.normal.y, 1.0f, 1.0e-4f);

 // The closest hit wins even when the farther primitive comes first.
    REQUIRE(field.trace(Vec3{0.0f, 2.0f, 0.0f}, -Vec3::unit_y(), 4.0f, 0x1u, sample));
    CHECK_NEAR(sample.point.y, 0.5f, 1.0e-4f);

 // The trace distance bounds the search.
    CHECK(!field.trace(Vec3{0.0f, 2.0f, 0.0f}, -Vec3::unit_y(), 0.5f, 0x1u, sample));

 // The mask filters the primitives: the query layer does not overlap.
    CHECK(!field.trace(Vec3{0.0f, 2.0f, 0.0f}, -Vec3::unit_y(), 4.0f, 0x2u, sample));
    CHECK(!field.trace(Vec3{3.0f, 2.0f, 0.0f}, -Vec3::unit_y(), 4.0f, 0x2u, sample));

 // A zero mask never traces.
    CHECK(!field.trace(Vec3{0.0f, 2.0f, 0.0f}, -Vec3::unit_y(), 4.0f, 0u, sample));

 // A plane is hit at its height and its normal faces the ray.
    FootGroundField plane_field;
    REQUIRE(plane_field.add_plane(Vec3{6.0f, -0.25f, 0.0f}, Vec3::unit_y(), 0x1u));
    REQUIRE(plane_field.trace(Vec3{6.0f, 2.0f, 0.0f}, -Vec3::unit_y(), 4.0f, 0x1u, sample));
    CHECK_NEAR(sample.point.y, -0.25f, 1.0e-4f);
    CHECK_NEAR(sample.normal.y, 1.0f, 1.0e-4f);

 // Degenerate primitives are rejected.
    CHECK(!field.add_sphere(Vec3{0.0f, 0.0f, 0.0f}, 0.0f, 0xFFFFFFFFu));
    CHECK(!field.add_sphere(Vec3{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f}, 1.0f, 0xFFFFFFFFu));
    CHECK(!field.add_plane(Vec3{0.0f, 0.0f, 0.0f}, Vec3{0.0f, 0.0f, 0.0f}, 0xFFFFFFFFu));
    CHECK(field.primitive_count() == 3);

 // The field has a fixed capacity.
    FootGroundField full;
    for (u32 index = 0; index < FootGroundField::kMaxPrimitives; ++index) {
        REQUIRE(full.add_sphere(Vec3{static_cast<f32>(index), 0.0f, 0.0f}, 0.1f, 0xFFFFFFFFu));
    }
    CHECK(!full.add_sphere(Vec3{0.0f, 0.0f, 0.0f}, 0.1f, 0xFFFFFFFFu));
    CHECK(full.primitive_count() == FootGroundField::kMaxPrimitives);

 // A vertical cylinder is hit on its top cap from above, through its side
 // from the equator, and missed outside its radius.
    FootGroundField cylinder_field;
    REQUIRE(cylinder_field.add_cylinder(Vec3{10.0f, 0.0f, 0.0f}, 0.5f, 1.0f, 0x1u));
    REQUIRE(cylinder_field.trace(Vec3{10.0f, 3.0f, 0.0f}, -Vec3::unit_y(), 4.0f, 0x1u, sample));
    CHECK_NEAR(sample.point.y, 1.0f, 1.0e-4f);
    CHECK_NEAR(sample.normal.y, 1.0f, 1.0e-4f);
    REQUIRE(cylinder_field.trace(Vec3{10.0f, 0.0f, 3.0f}, -Vec3::unit_z(), 4.0f, 0x1u, sample));
    CHECK_NEAR(sample.point.z, 0.5f, 1.0e-4f);
    CHECK(!cylinder_field.trace(Vec3{11.0f, 3.0f, 0.0f}, -Vec3::unit_y(), 4.0f, 0x1u, sample));
    CHECK(!cylinder_field.add_cylinder(Vec3{10.0f, 0.0f, 0.0f}, 0.0f, 1.0f, 0x1u));
    CHECK(!cylinder_field.add_cylinder(Vec3{10.0f, 0.0f, 0.0f}, 0.5f, -1.0f, 0x1u));
    CHECK(cylinder_field.primitive_count() == 1u);

 // A null user is a miss, not a crash.
    CHECK(!FootGroundField::trace_field(nullptr, Vec3{0.0f, 1.0f, 0.0f}, -Vec3::unit_y(), 1.0f, 0xFFFFFFFFu,
                                        sample));
}

TEST_CASE(anim_ray_box_padding_grazing_large_coords) {
    constexpr f32 kCoord = 1.0e6f;
    const Vec3 center{kCoord, kCoord, 0.0f};
    const Vec3 extents{1.0f, 1.0f, 1.0f};
    const Vec3 direction{0.0f, 0.0f, -1.0f};
    const Vec3 grazing{center.x - extents.x - 0.5f, center.y, 4.0f};

    f32 t = -1.0f;
    Vec3 normal{};
    CHECK(!ray_box(grazing, direction, center, extents, 10.0f, t, normal, 0.0f));

 // The the reference-derived padding (tolerance 0 -> the rounding-error floor, ~3.8
 // units at 1e6) expands the box enough to catch the grazing ray.
    const f32 padding = foot_padding_floor(grazing, center, extents, 0.0f);
    CHECK(padding > 0.5f);
    CHECK(ray_box(grazing, direction, center, extents, 10.0f, t, normal, padding));
 // Padding shifts the z entry face, so only require a finite forward hit.
    CHECK(std::isfinite(t));
    CHECK(t >= 0.0f);
    CHECK(t <= 10.0f);
}

TEST_CASE(anim_ray_box_padding_negative_tolerance_clamps) {
    constexpr f32 kCoord = 1.0e6f;
    const Vec3 center{kCoord, kCoord, 0.0f};
    const Vec3 extents{1.0f, 1.0f, 1.0f};
    const Vec3 direction{0.0f, 0.0f, -1.0f};
    const Vec3 grazing{center.x - extents.x - 0.5f, center.y, 4.0f};

    const f32 floor_padding = foot_padding_floor(grazing, center, extents, 0.0f);
    const f32 negative_padding = foot_padding_floor(grazing, center, extents, -25.0f);
    CHECK_NEAR(negative_padding, floor_padding, 1.0e-6f);
    CHECK(negative_padding >= 0.0f);

    f32 from_floor = -1.0f;
    f32 from_negative = -1.0f;
    Vec3 normal_floor{};
    Vec3 normal_negative{};
    CHECK(ray_box(grazing, direction, center, extents, 10.0f, from_floor, normal_floor, floor_padding));
    CHECK(ray_box(grazing, direction, center, extents, 10.0f, from_negative, normal_negative,
                  negative_padding));
    CHECK_NEAR(from_floor, from_negative, 1.0e-6f);

    f32 zero_t = -1.0f;
    Vec3 zero_normal{};
    CHECK(!ray_box(grazing, direction, center, extents, 10.0f, zero_t, zero_normal, 0.0f));
}

TEST_CASE(anim_ray_box_padding_floor_is_honoured) {
    constexpr f32 kCoord = 1.0e6f;
    const Vec3 center{kCoord, kCoord, 0.0f};
    const Vec3 extents{1.0f, 1.0f, 1.0f};
    const Vec3 direction{0.0f, 0.0f, -1.0f};

    const f32 max_abs_origin = std::max(std::fabs(center.x), std::fabs(center.y));
    const f32 max_box_coord =
        std::max(std::fabs(center.x) + extents.x,
                 std::max(std::fabs(center.y) + extents.y, std::fabs(center.z) + extents.z));
    const f32 floor = 16.0f * std::numeric_limits<f32>::epsilon() * (max_abs_origin + max_box_coord);
    const Vec3 probe{center.x - 2.0f, center.y, 4.0f};
    const f32 padding = foot_padding_floor(probe, center, extents, 0.0f);
    CHECK(padding >= floor);
    CHECK_NEAR(padding, floor, 1.0e-6f);

    f32 t = -1.0f;
    Vec3 normal{};
    const Vec3 inside{center.x - extents.x - floor * 0.5f, center.y, 4.0f};
    const Vec3 outside{center.x - extents.x - floor * 2.0f, center.y, 4.0f};
    CHECK(ray_box(inside, direction, center, extents, 10.0f, t, normal, padding));
    CHECK(!ray_box(outside, direction, center, extents, 10.0f, t, normal, padding));

    const f32 user_padding = foot_padding_floor(inside, center, extents, floor * 3.0f);
    CHECK_NEAR(user_padding, floor * 3.0f, 1.0e-4f);
}

TEST_CASE(anim_ray_box_padding_random_sweep_no_false_misses) {
    u64 seed = 0xC2B2AE3D27D4EB4Full;
    const auto rand01 = [&seed]() -> f64 {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<f64>(seed >> 11) / static_cast<f64>(1ull << 53);
    };

    const auto oracle = [](const Vec3& o, const Vec3& d, const Vec3& c, const Vec3& e, f32 max_dist,
                           f64& out_t) -> bool {
        const f64 org[3] = {static_cast<f64>(o.x), static_cast<f64>(o.y), static_cast<f64>(o.z)};
        const f64 dir[3] = {static_cast<f64>(d.x), static_cast<f64>(d.y), static_cast<f64>(d.z)};
        const f64 mn[3] = {static_cast<f64>(c.x) - static_cast<f64>(e.x),
                           static_cast<f64>(c.y) - static_cast<f64>(e.y),
                           static_cast<f64>(c.z) - static_cast<f64>(e.z)};
        const f64 mx[3] = {static_cast<f64>(c.x) + static_cast<f64>(e.x),
                           static_cast<f64>(c.y) + static_cast<f64>(e.y),
                           static_cast<f64>(c.z) + static_cast<f64>(e.z)};
        f64 t_min = 0.0;
        f64 t_max = static_cast<f64>(max_dist);
        for (int axis = 0; axis < 3; ++axis) {
            if (std::fabs(dir[axis]) < 1.0e-8) {
                if (org[axis] < mn[axis] || org[axis] > mx[axis]) {
                    return false;
                }
                continue;
            }
            const f64 inverse = 1.0 / dir[axis];
            f64 near_t = (mn[axis] - org[axis]) * inverse;
            f64 far_t = (mx[axis] - org[axis]) * inverse;
            if (near_t > far_t) {
                const f64 swap = near_t;
                near_t = far_t;
                far_t = swap;
            }
            t_min = std::max(t_min, near_t);
            t_max = std::min(t_max, far_t);
            if (t_min > t_max) {
                return false;
            }
        }
        if (t_max < 0.0) {
            return false;
        }
        out_t = t_min;
        return true;
    };

    constexpr f64 kCoord = 1.0e6;
    u32 oracle_hits = 0u;
    u32 false_misses = 0u;
    for (u32 trial = 0; trial < 512u; ++trial) {
        Vec3 direction;
        for (;;) {
            direction = {static_cast<f32>(2.0 * rand01() - 1.0), static_cast<f32>(2.0 * rand01() - 1.0),
                         static_cast<f32>(2.0 * rand01() - 1.0)};
            if (std::fabs(direction.x) > 1.0e-3f && std::fabs(direction.y) > 1.0e-3f &&
                std::fabs(direction.z) > 1.0e-3f) {
                break;
            }
        }
        direction = normalize(direction);
        const Vec3 center{static_cast<f32>(kCoord * (2.0 * rand01() - 1.0)),
                          static_cast<f32>(kCoord * (2.0 * rand01() - 1.0)),
                          static_cast<f32>(kCoord * (2.0 * rand01() - 1.0))};
        const Vec3 extents{static_cast<f32>(0.5 + 1.5 * rand01()),
                           static_cast<f32>(0.5 + 1.5 * rand01()),
                           static_cast<f32>(0.5 + 1.5 * rand01())};
        const f32 travel = static_cast<f32>(5.0 + 45.0 * rand01());
        const Vec3 target{center.x + extents.x * 0.5f, center.y - extents.y * 0.5f,
                          center.z + extents.z * 0.5f};
        const Vec3 origin = target - direction * travel;
        const f32 max_distance = travel + 10.0f;

        f64 oracle_t = -1.0;
        if (!oracle(origin, direction, center, extents, max_distance, oracle_t)) {
            continue;
        }
        ++oracle_hits;

        const f32 padding = foot_padding_floor(origin, center, extents, 0.0f);
        f32 t = -1.0f;
        Vec3 normal{};
        if (!ray_box(origin, direction, center, extents, max_distance, t, normal, padding)) {
            ++false_misses;
        }
    }
    REQUIRE(oracle_hits > 100u);
    CHECK(false_misses == 0u);
}

TEST_CASE(anim_foot_plant_tracker_plants_locks_and_releases) {
    const Skeleton skeleton = make_humanoid();
    FootPlacement placement;
    REQUIRE(placement.bind(skeleton));
    const Pose input = bind_pose(skeleton);

    FootGroundField field;
    REQUIRE(field.add_plane(Vec3{0.0f, -0.05f, 0.0f}, Vec3::unit_y(), 0xFFFFFFFFu));
    const FootGroundQuery query = make_query(field);

    FootPlantTracker tracker;
    FootPlantSettings settings;

 // The first frame plants both feet: the animated speed is zero and the
 // ground is just below the foot.
    CHECK_NEAR(foot_position(input, skeleton, kFootL).y, 0.0f, 1.0e-4f);
    const FootPlantResult planted = tracker.update(placement, input, query, 1.0f / 60.0f, settings);
    CHECK(planted.planted_feet == 2);
    CHECK(planted.traced_feet == 2);
    CHECK(planted.left_state.phase == FootPlantPhase::Planted);
    CHECK(planted.right_state.phase == FootPlantPhase::Planted);
    CHECK(planted.left.hit);
    CHECK(planted.right.hit);
    CHECK_NEAR(planted.left.point.y, -0.05f, 1.0e-4f);

 // The lock holds the ground point even when the ground moves a little:
 // a planted foot does not slide.
    FootGroundField raised;
    REQUIRE(raised.add_plane(Vec3{0.0f, -0.02f, 0.0f}, Vec3::unit_y(), 0xFFFFFFFFu));
    const FootGroundQuery raised_query = make_query(raised);
    const FootPlantResult held = tracker.update(placement, input, raised_query, 1.0f / 60.0f, settings);
    CHECK(held.left_state.phase == FootPlantPhase::Planted);
    CHECK_NEAR(held.left.point.y, -0.05f, 1.0e-4f);
    CHECK_NEAR(held.right.point.y, -0.05f, 1.0e-4f);

 // A ground that moves past the replant distance re-plants the foot.
    FootGroundField moved;
    REQUIRE(moved.add_plane(Vec3{0.0f, -0.35f, 0.0f}, Vec3::unit_y(), 0xFFFFFFFFu));
    const FootGroundQuery moved_query = make_query(moved);
    const FootPlantResult replanted = tracker.update(placement, input, moved_query, 1.0f / 60.0f, settings);
    CHECK(replanted.left_state.phase == FootPlantPhase::Replanted);
    CHECK_NEAR(replanted.left.point.y, -0.35f, 1.0e-4f);

 // Lifting the character releases the lock.
    Pose lifted = input;
    lifted.local[kRoot].position += Vec3{0.0f, 0.60f, 0.0f};
    FootGroundField ground;
    REQUIRE(ground.add_plane(Vec3{0.0f, -0.05f, 0.0f}, Vec3::unit_y(), 0xFFFFFFFFu));
    const FootGroundQuery ground_query = make_query(ground);
    FootPlantTracker release_tracker;
    const FootPlantResult first =
        release_tracker.update(placement, input, ground_query, 1.0f / 60.0f, settings);
    CHECK(first.planted_feet == 2);
    const FootPlantResult released =
        release_tracker.update(placement, lifted, ground_query, 1.0f / 60.0f, settings);
    CHECK(released.planted_feet == 0);
    CHECK(released.left_state.phase == FootPlantPhase::Unplanted);
    CHECK(!released.left_state.locked);

 // A steep surface is a wall, not ground: the trace counts as a miss.
    FootGroundField wall;
    REQUIRE(wall.add_plane(Vec3{0.0f, 0.0f, 0.0f}, normalize(Vec3{1.0f, 0.2f, 0.0f}), 0xFFFFFFFFu));
    const FootGroundQuery wall_query = make_query(wall);
    FootPlantTracker wall_tracker;
    const FootPlantResult on_wall = wall_tracker.update(placement, input, wall_query, 1.0f / 60.0f, settings);
    CHECK(on_wall.traced_feet == 0);
    CHECK(on_wall.planted_feet == 0);
    CHECK(!on_wall.left.hit);

 // The lock timeout releases the lock even when the foot never moves.
    FootPlantTracker timeout_tracker;
    FootPlantSettings timeout_settings = settings;
    timeout_settings.max_lock_time = 0.01f;
    const FootPlantResult timeout_plant =
        timeout_tracker.update(placement, input, ground_query, 1.0f / 60.0f, timeout_settings);
    CHECK(timeout_plant.planted_feet == 2);
    const FootPlantResult timeout_released =
        timeout_tracker.update(placement, input, ground_query, 1.0f / 60.0f, timeout_settings);
    CHECK(timeout_released.planted_feet == 0);
    CHECK(timeout_released.left_state.phase == FootPlantPhase::Unplanted);
 // A released lock needs a fresh contact: the foot stays unlocked while it
 // is still on the ground.
    const FootPlantResult still_released =
        timeout_tracker.update(placement, input, ground_query, 1.0f / 60.0f, timeout_settings);
    CHECK(still_released.planted_feet == 0);
 // Lifting the foot ends the release; the next contact plants again.
    Pose timeout_lifted = input;
    timeout_lifted.local[kRoot].position += Vec3{0.0f, 0.60f, 0.0f};
    const FootPlantResult left_contact =
        timeout_tracker.update(placement, timeout_lifted, ground_query, 1.0f / 60.0f, timeout_settings);
    CHECK(left_contact.planted_feet == 0);
 // The foot comes back down fast, so the first contact does not plant yet.
    const FootPlantResult fast_contact =
        timeout_tracker.update(placement, input, ground_query, 1.0f / 60.0f, timeout_settings);
    CHECK(fast_contact.planted_feet == 0);
    const FootPlantResult timeout_replanted =
        timeout_tracker.update(placement, input, ground_query, 1.0f / 60.0f, timeout_settings);
    CHECK(timeout_replanted.planted_feet == 2);

 // reset() clears the state.
    tracker.reset();
    CHECK(tracker.left_state().phase == FootPlantPhase::Unplanted);
    CHECK(!tracker.left_state().locked);
    CHECK(tracker.right_state().phase == FootPlantPhase::Unplanted);
}

TEST_CASE(anim_foot_plant_tracker_is_deterministic_and_guards_nan) {
    const Skeleton skeleton = make_humanoid();
    FootPlacement placement;
    REQUIRE(placement.bind(skeleton));
    const Pose input = bind_pose(skeleton);

    FootGroundField field;
    REQUIRE(field.add_plane(Vec3{0.0f, -0.05f, 0.0f}, Vec3::unit_y(), 0xFFFFFFFFu));
    const FootGroundQuery query = make_query(field);

    FootPlantTracker first;
    FootPlantTracker second;
    for (u32 frame = 0; frame < 8u; ++frame) {
        const FootPlantResult a = first.update(placement, input, query, 1.0f / 60.0f);
        const FootPlantResult b = second.update(placement, input, query, 1.0f / 60.0f);
        CHECK(a.planted_feet == b.planted_feet);
        CHECK(a.traced_feet == b.traced_feet);
        CHECK(a.left_state.phase == b.left_state.phase);
        CHECK(distance(a.left.point, b.left.point) < 1.0e-6f);
        CHECK(distance(a.right.point, b.right.point) < 1.0e-6f);
    }

 // A non-finite pose is rejected and leaves the tracker untouched.
    Pose broken = input;
    broken.local[kRoot].position.y = std::numeric_limits<f32>::quiet_NaN();
    const FootPlantResult rejected = first.update(placement, broken, query, 1.0f / 60.0f);
    CHECK(rejected.planted_feet == 0);
    CHECK(rejected.traced_feet == 0);
    CHECK(first.left_state().phase == FootPlantPhase::Planted);

 // An invalid query never traces and never plants.
    FootGroundQuery invalid;
    FootPlantTracker invalid_tracker;
    const FootPlantResult no_query = invalid_tracker.update(placement, input, invalid, 1.0f / 60.0f);
    CHECK(no_query.traced_feet == 0);
    CHECK(no_query.planted_feet == 0);
    CHECK(!no_query.left.hit);

 // An unbound placement is a no-op.
    FootPlacement unbound;
    FootPlantTracker unbound_tracker;
    const FootPlantResult no_binding = unbound_tracker.update(unbound, input, query, 1.0f / 60.0f);
    CHECK(no_binding.planted_feet == 0);
    CHECK(no_binding.traced_feet == 0);
}

TEST_CASE(anim_foot_placement_pelvis_tilt_is_bounded) {
    const Skeleton skeleton = make_humanoid();
    FootPlacement placement;
    REQUIRE(placement.bind(skeleton));
    const Pose input = bind_pose(skeleton);

    const Vec3 slope_normal = normalize(Vec3{0.6f, 0.8f, 0.0f});
    FootGroundSample left;
    left.hit = true;
    left.point = {0.0f, 0.0f, 0.0f};
    left.normal = slope_normal;
    FootGroundSample right = left;

 // The default keeps the pelvis upright.
    FootPlacementSettings upright;
    const FootPlacementReport flat = placement.solve(input, left, right, upright);
    CHECK(flat.finite);
    CHECK_NEAR(flat.pelvis_tilt_degrees, 0.0f, 1.0e-6f);

 // The tilt is bounded by the setting.
    FootPlacementSettings tilted = upright;
    tilted.pelvis_max_tilt_degrees = 10.0f;
    const FootPlacementReport report = placement.solve(input, left, right, tilted);
    CHECK(report.finite);
    CHECK_NEAR(report.pelvis_tilt_degrees, 10.0f, 1.0e-3f);

 // The pelvis leans toward the ground normal.
    const Vec3 pelvis_up = global_rotation(report.pose, skeleton, kPelvis).rotate(Vec3::unit_y());
    CHECK(dot(pelvis_up, slope_normal) > dot(Vec3::unit_y(), slope_normal));

 // A zero-degree limit changes nothing.
    FootPlacementSettings no_tilt = upright;
    no_tilt.pelvis_max_tilt_degrees = 0.0f;
    const FootPlacementReport unchanged = placement.solve(input, left, right, no_tilt);
    CHECK_NEAR(unchanged.pelvis_tilt_degrees, 0.0f, 1.0e-6f);
    for (usize index = 0; index < skeleton.bone_count(); ++index) {
        const Mat4 a = rig_global_matrix(flat.pose, skeleton, static_cast<BoneIndex>(index));
        const Mat4 b = rig_global_matrix(unchanged.pose, skeleton, static_cast<BoneIndex>(index));
        for (usize element = 0; element < 16; ++element) {
            CHECK_NEAR(a.m[element], b.m[element], 1.0e-6f);
        }
    }
}

TEST_CASE(anim_foot_placement_pelvis_correction_fades_with_alpha) {
 // `alpha` is the weight of the whole solve. The pelvis translation and the tilt are part
 // of it, so both have to fade with it. They did not: at weight zero the foot solve ran as
 // a no-op while the pelvis still took the full correction, leaving the character lowered
 // by up to pelvis_max_drop with nothing left to explain the offset (measured: pelvis
 // -0.151 and a 19.29 degree tilt at alpha 0 on ground that needed -0.15).
    const Skeleton skeleton = make_humanoid();
    FootPlacement placement;
    REQUIRE(placement.bind(skeleton));
    const Pose input = bind_pose(skeleton);
    const f32 pelvis_before = foot_position(input, skeleton, kPelvis).y;

    FootGroundSample left;
    left.hit = true;
    left.point = {0.1f, -0.20f, 0.0f};
    left.normal = Vec3::unit_y();
    FootGroundSample right = left;
    right.point.x = -0.1f;

    FootPlacementSettings full;
    full.pelvis_max_drop = 0.30f;
    const FootPlacementReport at_full = placement.solve(input, left, right, full);
    REQUIRE(at_full.finite);
    CHECK(at_full.pelvis_drop > 0.10f);

    FootPlacementSettings half = full;
    half.alpha = 0.5f;
    const FootPlacementReport at_half = placement.solve(input, left, right, half);
    CHECK_NEAR(at_half.pelvis_drop, at_full.pelvis_drop * 0.5f, 1.0e-4f);
    CHECK_NEAR(foot_position(at_half.pose, skeleton, kPelvis).y - pelvis_before, -at_half.pelvis_drop, 1.0e-5f);

    FootPlacementSettings zero = full;
    zero.alpha = 0.0f;
    const FootPlacementReport at_zero = placement.solve(input, left, right, zero);
    CHECK(at_zero.finite);
    CHECK_NEAR(at_zero.pelvis_drop, 0.0f, 1.0e-6f);
    for (usize index = 0; index < kBoneCount; ++index) {
        const auto bone = static_cast<BoneIndex>(index);
        CHECK_NEAR(foot_position(at_zero.pose, skeleton, bone).y, foot_position(input, skeleton, bone).y, 1.0e-6f);
    }

 // The tilt fades with the same weight.
    const Vec3 slope = normalize(Vec3{0.6f, 0.8f, 0.0f});
    FootGroundSample slanted;
    slanted.hit = true;
    slanted.point = {0.1f, -0.02f, 0.0f};
    slanted.normal = slope;
    FootGroundSample slanted_right = slanted;
    slanted_right.point.x = -0.1f;

    FootPlacementSettings tilted;
    tilted.pelvis_max_tilt_degrees = 30.0f;
    const FootPlacementReport tilt_full = placement.solve(input, slanted, slanted_right, tilted);
    REQUIRE(tilt_full.pelvis_tilt_degrees > 5.0f);

    FootPlacementSettings tilt_zero = tilted;
    tilt_zero.alpha = 0.0f;
    const FootPlacementReport tilt_none = placement.solve(input, slanted, slanted_right, tilt_zero);
    CHECK_NEAR(tilt_none.pelvis_tilt_degrees, 0.0f, 1.0e-6f);
    CHECK_NEAR(global_rotation(tilt_none.pose, skeleton, kPelvis).w, 1.0f, 1.0e-6f);
}

TEST_CASE(anim_foot_placement_bent_knee_does_not_raise_the_pelvis) {
 // A leg runs out of range on the low side when the target is farther than full extension
 // and on the high side when it is closer than the folded limit |upper - lower|. The rise
 // term measured against full extension, so it went negative for every bent knee - the
 // normal case - and any positive pelvis_max_rise lifted the character off the ground
 // whenever its legs were not perfectly straight (measured: +0.20, the whole budget, on a
 // knee bent to 0.55 of a 0.90 leg).
    const Skeleton skeleton = make_humanoid();
    FootPlacement placement;
    REQUIRE(placement.bind(skeleton));
    const Pose input = bind_pose(skeleton);
    const f32 pelvis_before = foot_position(input, skeleton, kPelvis).y;

 // Ground well above the sole: the knee is deeply bent and nothing is out of reach.
    FootGroundSample left;
    left.hit = true;
    left.point = {0.1f, 0.35f, 0.0f};
    left.normal = Vec3::unit_y();
    FootGroundSample right = left;
    right.point.x = -0.1f;

    FootPlacementSettings settings;
    settings.pelvis_max_drop = 0.30f;
    settings.pelvis_max_rise = 0.20f;
    const FootPlacementReport report = placement.solve(input, left, right, settings);
    REQUIRE(report.finite);
    CHECK_NEAR(report.pelvis_drop, 0.0f, 1.0e-5f);
    CHECK_NEAR(foot_position(report.pose, skeleton, kPelvis).y, pelvis_before, 1.0e-6f);

 // Ground far below still sinks the pelvis: the drop side is unaffected by the fix.
    FootGroundSample low = left;
    low.point.y = -0.20f;
    FootGroundSample low_right = low;
    low_right.point.x = -0.1f;
    const FootPlacementReport dropped = placement.solve(input, low, low_right, settings);
    CHECK(dropped.pelvis_drop > 0.10f);
    CHECK(foot_position(dropped.pose, skeleton, kPelvis).y < pelvis_before - 0.10f);
}
