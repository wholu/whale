
// reference): "RelativeIKOp: Blend to Source (Body Points)" retarget op.


#include "whale/animation/ControlRig.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Retarget.h"
#include "whale/animation/Skeleton.h"
#include "test_framework.h"

#include <cmath>
#include <limits>
#include <span>
#include <vector>

using namespace whale;
using namespace whale::anim;

namespace {

enum ChainBone : BoneIndex {
    kBase = 0,
    kMid = 1,
    kEnd = 2,
    kBoneCount = 3,
};

// A small bent 3-bone chain: analytic two-bone solve, with enough slack that
// the body-point goal stays reachable for the test centre offsets.
Skeleton make_chain() {
    std::vector<BoneDesc> descs(kBoneCount);
    const char* names[kBoneCount] = {"base", "mid", "end"};
    const BoneIndex parents[kBoneCount] = {kInvalidBone, kBase, kMid};
    const Vec3 locals[kBoneCount] = {
        {0.0f, 0.0f, 0.0f},
        {0.5f, -0.3f, 0.0f},
        {0.0f, -0.6f, 0.0f},
    };
    for (usize index = 0; index < kBoneCount; ++index) {
        descs[index].name = names[index];
        descs[index].name_hash = hash_name(names[index]);
        descs[index].parent = parents[index];
        descs[index].bind_local.position = locals[index];
    }
    Skeleton skeleton;
    CHECK(skeleton.build(descs));
    return skeleton;
}

Pose bind_pose(const Skeleton& skeleton) {
    Pose pose;
    pose.reset_to_bind(skeleton);
    return pose;
}

Quat matrix_rotation(const Mat4& matrix) {
    const f32 trace = matrix.m[0] + matrix.m[5] + matrix.m[10];
    if (trace > 0.0f) {
        const f32 scale = std::sqrt(trace + 1.0f) * 2.0f;
        return Quat{(matrix.m[6] - matrix.m[9]) / scale, (matrix.m[8] - matrix.m[2]) / scale,
                    (matrix.m[1] - matrix.m[4]) / scale, 0.25f * scale}
            .normalized();
    }
    if (matrix.m[0] > matrix.m[5] && matrix.m[0] > matrix.m[10]) {
        const f32 scale = std::sqrt(1.0f + matrix.m[0] - matrix.m[5] - matrix.m[10]) * 2.0f;
        return Quat{0.25f * scale, (matrix.m[4] + matrix.m[1]) / scale,
                    (matrix.m[8] + matrix.m[2]) / scale, (matrix.m[6] - matrix.m[9]) / scale}
            .normalized();
    }
    if (matrix.m[5] > matrix.m[10]) {
        const f32 scale = std::sqrt(1.0f + matrix.m[5] - matrix.m[0] - matrix.m[10]) * 2.0f;
        return Quat{(matrix.m[4] + matrix.m[1]) / scale, 0.25f * scale,
                    (matrix.m[6] + matrix.m[9]) / scale, (matrix.m[8] - matrix.m[2]) / scale}
            .normalized();
    }
    const f32 scale = std::sqrt(1.0f + matrix.m[10] - matrix.m[0] - matrix.m[5]) * 2.0f;
    return Quat{(matrix.m[8] + matrix.m[2]) / scale, (matrix.m[6] + matrix.m[9]) / scale,
                0.25f * scale, (matrix.m[1] - matrix.m[4]) / scale}
        .normalized();
}

Quat end_rotation(const Pose& pose, const Skeleton& skeleton, BoneIndex bone) {
    return matrix_rotation(rig_global_matrix(pose, skeleton, bone));
}

// Global position of a local-space centre attached to the given bone:
// BoneGlobal.TransformPosition(centre).
Vec3 body_point(const Pose& pose, const Skeleton& skeleton, BoneIndex bone, const Vec3& centre) {
    return rig_global_position(pose, skeleton, bone) + end_rotation(pose, skeleton, bone).rotate(centre);
}

Quat lerp_normalized(const Quat& a, const Quat& b, f32 t) {
    return Quat{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t,
                a.w + (b.w - a.w) * t}
        .normalized();
}

bool matrix_near(const Mat4& a, const Mat4& b, f32 epsilon) {
    for (usize index = 0; index < 16; ++index) {
        if (std::fabs(a.m[index] - b.m[index]) > epsilon) {
            return false;
        }
    }
    return true;
}

bool pose_near(const Pose& a, const Pose& b, const Skeleton& skeleton, f32 epsilon) {
    if (a.local.size() < skeleton.bone_count() || b.local.size() < skeleton.bone_count()) {
        return false;
    }
    for (usize index = 0; index < skeleton.bone_count(); ++index) {
        if (!matrix_near(rig_global_matrix(a, skeleton, static_cast<BoneIndex>(index)),
                         rig_global_matrix(b, skeleton, static_cast<BoneIndex>(index)), epsilon)) {
            return false;
        }
    }
    return true;
}

IkRetargetChainPair make_pair() {
    IkRetargetChainPair pair{};
    pair.source_start = hash_name("base");
    pair.source_end = hash_name("end");
    pair.target_start = hash_name("base");
    pair.target_end = hash_name("end");
    return pair;
}

RetargetOptions make_options() {
    RetargetOptions options;
    options.preserve_foot_contact = false;
    return options;
}

} // namespace

TEST_CASE(ik_blend_to_source_body_points_near_zero_blend_is_noop) {
    const Skeleton skeleton = make_chain();
    const IkRetargetChainPair pair = make_pair();

    IkRetargeter off;
    REQUIRE(off.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));
    IkRetargeter on;
    REQUIRE(on.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));
    on.set_blend_to_source_body_points(true);
    on.set_blend_to_source_blend_alpha(1.0e-8f); // ~0: below the epsilon gate
    on.set_blend_to_source_rotation_alpha(1.0f);
    on.set_blend_to_source_body_centres({0.06f, 0.0f, 0.0f}, {0.0f, 0.05f, 0.0f});

    const Pose source = bind_pose(skeleton);
    const RetargetOptions options = make_options();
    Pose baseline = bind_pose(skeleton);
    REQUIRE(off.apply(source, skeleton, baseline, skeleton, options));
    Pose blended = bind_pose(skeleton);
    REQUIRE(on.apply(source, skeleton, blended, skeleton, options));
    CHECK(blended.finite());
    CHECK(pose_near(baseline, blended, skeleton, 0.0f));
}

TEST_CASE(ik_blend_to_source_body_points_places_target_centre_at_source_point) {
    const Skeleton skeleton = make_chain();
    const IkRetargetChainPair pair = make_pair();
    IkRetargeter retargeter;
    REQUIRE(retargeter.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));

    const Vec3 source_centre{0.06f, 0.0f, 0.0f};
    const Vec3 target_centre{0.0f, 0.05f, 0.0f};
    retargeter.set_blend_to_source_body_points(true);
    retargeter.set_blend_to_source_blend_alpha(1.0f);
    retargeter.set_blend_to_source_rotation_alpha(1.0f);
    retargeter.set_blend_to_source_body_centres(source_centre, target_centre);

    const Pose source = bind_pose(skeleton);
    const Vec3 source_body_point = body_point(source, skeleton, kEnd, source_centre);
    Pose target = bind_pose(skeleton);
    REQUIRE(retargeter.apply(source, skeleton, target, skeleton, make_options()));
    CHECK(target.finite());

    // Matched ref pose => GoalRotation is identity, so DesiredGoalPosition is
    // SourceBodyPoint - TargetBodyCentre. This term is the point of the op.
    const Vec3 expected_goal = source_body_point - target_centre;
    CHECK(distance(rig_global_position(target, skeleton, kEnd), expected_goal) < 2.0e-2f);
    // With that goal solved, the target centre lands on the source body point.
    CHECK(distance(body_point(target, skeleton, kEnd, target_centre), source_body_point) < 2.0e-2f);
}

TEST_CASE(ik_blend_to_source_body_points_rotation_blend_is_normalized_lerp) {
    const Skeleton skeleton = make_chain();
    const IkRetargetChainPair pair = make_pair();
    IkRetargeter retargeter;
    REQUIRE(retargeter.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));

    Pose source = bind_pose(skeleton);
    source.local[kEnd].rotation = Quat::from_axis_angle(Vec3::unit_z(), 0.6f);
    const Quat source_end_rotation = end_rotation(source, skeleton, kEnd);
    // Bind ref pose has identity end rotations, so the base GoalRot and the
    // source-delta SourceGoalRot coincide; the lerp endpoint is source_delta.
    const Quat source_delta = source_end_rotation.normalized();
    const Quat expected = lerp_normalized(source_delta, source_delta, 0.5f);

    const Vec3 source_centre{0.06f, 0.0f, 0.0f};
    const Vec3 target_centre{0.0f, 0.05f, 0.0f};
    retargeter.set_blend_to_source_body_points(true);
    retargeter.set_blend_to_source_blend_alpha(1.0f);
    retargeter.set_blend_to_source_rotation_alpha(0.5f);
    retargeter.set_blend_to_source_body_centres(source_centre, target_centre);

    const Vec3 source_body_point = body_point(source, skeleton, kEnd, source_centre);
    Pose target = bind_pose(skeleton);
    REQUIRE(retargeter.apply(source, skeleton, target, skeleton, make_options()));
    CHECK(target.finite());
    const Quat actual = end_rotation(target, skeleton, kEnd);
    CHECK_NEAR(actual.length(), 1.0f, 1.0e-4f);
    CHECK(std::fabs(actual.x * expected.x + actual.y * expected.y + actual.z * expected.z +
                    actual.w * expected.w) > 0.9999f);
    // The blended rotation is also what the position term rotates with.
    CHECK(distance(body_point(target, skeleton, kEnd, target_centre), source_body_point) < 2.0e-2f);

    // rotation_alpha == 0 disables the rotation block; the goal is unchanged.
    retargeter.set_blend_to_source_rotation_alpha(0.0f);
    Pose unrotated = bind_pose(skeleton);
    REQUIRE(retargeter.apply(source, skeleton, unrotated, skeleton, make_options()));
    CHECK(pose_near(target, unrotated, skeleton, 1.0e-4f));
}

TEST_CASE(ik_blend_to_source_body_points_rejects_nonfinite_config) {
    const Skeleton skeleton = make_chain();
    const IkRetargetChainPair pair = make_pair();
    IkRetargeter off;
    REQUIRE(off.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));
    IkRetargeter on;
    REQUIRE(on.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));

    const Pose source = bind_pose(skeleton);
    const RetargetOptions options = make_options();
    Pose baseline = bind_pose(skeleton);
    REQUIRE(off.apply(source, skeleton, baseline, skeleton, options));

    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const Vec3 good_source{0.06f, 0.0f, 0.0f};
    const Vec3 good_target{0.0f, 0.05f, 0.0f};
    const auto expect_rejected = [&](const Vec3& source_centre, const Vec3& target_centre, f32 blend_alpha,
                                     f32 rotation_alpha) {
        on.set_blend_to_source_body_points(true);
        on.set_blend_to_source_blend_alpha(blend_alpha);
        on.set_blend_to_source_rotation_alpha(rotation_alpha);
        on.set_blend_to_source_body_centres(source_centre, target_centre);
        Pose target = bind_pose(skeleton);
        REQUIRE(on.apply(source, skeleton, target, skeleton, options));
        CHECK(target.finite());
        CHECK(pose_near(baseline, target, skeleton, 0.0f));
    };

    expect_rejected({nan, 0.0f, 0.0f}, good_target, 1.0f, 1.0f);
    expect_rejected(good_source, {0.0f, nan, 0.0f}, 1.0f, 1.0f);
    expect_rejected(good_source, good_target, nan, 1.0f);
    expect_rejected(good_source, good_target, 1.0f, nan);
}
