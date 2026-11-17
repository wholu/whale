#include "whale/animation/ControlRig.h"
#include "whale/animation/FootPlacement.h"
#include "whale/animation/Ik.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Retarget.h"
#include "whale/animation/Skeleton.h"
#include "test_framework.h"

#include <array>
#include <cmath>
#include <limits>
#include <span>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::anim;

namespace {

enum HumanoidBone : BoneIndex {
    kRoot = 0,
    kPelvis,
    kSpine,
    kNeck,
    kHead,
    kClavL,
    kUpperArmL,
    kLowerArmL,
    kHandL,
    kClavR,
    kUpperArmR,
    kLowerArmR,
    kHandR,
    kThighL,
    kCalfL,
    kFootL,
    kToeL,
    kThighR,
    kCalfR,
    kFootR,
    kToeR,
    kFingerL,
    kBoneCount,
};

constexpr BoneIndex kHumanoidBones = kToeR + 1;

struct HumanoidOptions {
    bool renamed = false;
    bool with_finger = false;
    f32 scale = 1.0f;
    f32 leg_scale = 1.0f;
    f32 arm_scale = 1.0f;
};

const char* const kPlainNames[kHumanoidBones] = {
    "root",        "pelvis", "spine",      "neck",        "head",        "clavicle_l", "upper_arm_l",
    "lower_arm_l", "hand_l", "clavicle_r", "upper_arm_r", "lower_arm_r", "hand_r",     "thigh_l",
    "calf_l",      "foot_l", "toe_l",      "thigh_r",     "calf_r",      "foot_r",     "toe_r",
};

const char* const kRenamedNames[kHumanoidBones] = {
    "Root",
    "Hips",
    "Spine",
    "Neck",
    "Head",
    "Clavicle_L",
    "mixamorig:LeftArm",
    "mixamorig:LeftForeArm",
    "mixamorig:LeftHand",
    "Clavicle_R",
    "mixamorig:RightArm",
    "mixamorig:RightForeArm",
    "mixamorig:RightHand",
    "mixamorig:LeftUpLeg",
    "mixamorig:LeftLeg",
    "mixamorig:LeftFoot",
    "mixamorig:LeftToeBase",
    "mixamorig:RightUpLeg",
    "mixamorig:RightLeg",
    "mixamorig:RightFoot",
    "mixamorig:RightToeBase",
};

Skeleton make_humanoid(const HumanoidOptions& options = {}) {
    const usize count = options.with_finger ? static_cast<usize>(kBoneCount) : static_cast<usize>(kHumanoidBones);
    std::vector<BoneDesc> descs(count);
    const char* const* names = options.renamed ? kRenamedNames : kPlainNames;

    const auto add = [&](BoneIndex index, BoneIndex parent, const Vec3& local) {
        descs[index].name = names[index];
        descs[index].name_hash = hash_name(names[index]);
        descs[index].parent = parent;
        descs[index].bind_local.position = local * options.scale;
    };

    add(kRoot, kInvalidBone, {0.0f, 0.0f, 0.0f});
    add(kPelvis, kRoot, {0.0f, 1.0f, 0.0f});
    add(kSpine, kPelvis, {0.0f, 0.2f, 0.0f});
    add(kNeck, kSpine, {0.0f, 0.5f, 0.0f});
    add(kHead, kNeck, {0.0f, 0.2f, 0.0f});
    add(kClavL, kSpine, {0.1f, 0.4f, 0.0f});
    add(kUpperArmL, kClavL, {0.2f, 0.0f, 0.0f});
    add(kLowerArmL, kUpperArmL, {0.3f * options.arm_scale, 0.0f, 0.0f});
    add(kHandL, kLowerArmL, {0.25f, 0.0f, 0.0f});
    add(kClavR, kSpine, {-0.1f, 0.4f, 0.0f});
    add(kUpperArmR, kClavR, {-0.2f, 0.0f, 0.0f});
    add(kLowerArmR, kUpperArmR, {-0.3f * options.arm_scale, 0.0f, 0.0f});
    add(kHandR, kLowerArmR, {-0.25f, 0.0f, 0.0f});
    add(kThighL, kPelvis, {0.1f, -0.1f * options.leg_scale, 0.0f});
    add(kCalfL, kThighL, {0.0f, -0.45f * options.leg_scale, 0.0f});
    add(kFootL, kCalfL, {0.0f, -0.45f * options.leg_scale, 0.0f});
    add(kToeL, kFootL, {0.0f, 0.0f, 0.15f});
    add(kThighR, kPelvis, {-0.1f, -0.1f * options.leg_scale, 0.0f});
    add(kCalfR, kThighR, {0.0f, -0.45f * options.leg_scale, 0.0f});
    add(kFootR, kCalfR, {0.0f, -0.45f * options.leg_scale, 0.0f});
    add(kToeR, kFootR, {0.0f, 0.0f, 0.15f});
    if (options.with_finger) {
        descs[kFingerL].name = options.renamed ? "mixamorig:LeftHandIndex1" : "finger_l";
        descs[kFingerL].name_hash = hash_name(descs[kFingerL].name);
        descs[kFingerL].parent = kHandL;
        descs[kFingerL].bind_local.position = Vec3{0.08f, 0.0f, 0.0f} * options.scale;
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

Vec3 position(const Pose& pose, const Skeleton& skeleton, BoneIndex bone) {
    return rig_global_position(pose, skeleton, bone);
}

Quat rotation(const Pose& pose, const Skeleton& skeleton, BoneIndex bone) {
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
        result.z = (matrix.m[8] + matrix.m[2]) / scale;
    } else if (matrix.m[5] > matrix.m[10]) {
        const f32 scale = std::sqrt(1.0f + matrix.m[5] - matrix.m[0] - matrix.m[10]) * 2.0f;
        result.w = (matrix.m[8] - matrix.m[2]) / scale;
        result.x = (matrix.m[4] + matrix.m[1]) / scale;
        result.y = 0.25f * scale;
        result.z = (matrix.m[6] + matrix.m[9]) / scale;
    } else {
        const f32 scale = std::sqrt(1.0f + matrix.m[10] - matrix.m[0] - matrix.m[5]) * 2.0f;
        result.w = (matrix.m[1] - matrix.m[4]) / scale;
        result.x = (matrix.m[8] + matrix.m[2]) / scale;
        result.y = (matrix.m[6] + matrix.m[9]) / scale;
        result.z = 0.25f * scale;
    }
    return result.normalized();
}

f32 quat_dot(const Quat& a, const Quat& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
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

FootGroundSample ground_at(const Pose& pose, const Skeleton& skeleton, BoneIndex foot, f32 height,
                           const Vec3& normal = Vec3::unit_y()) {
    FootGroundSample sample;
    sample.hit = true;
    const Vec3 foot_position = position(pose, skeleton, foot);
    sample.point = {foot_position.x, height, foot_position.z};
    sample.normal = normal;
    return sample;
}

// The same humanoid, but the root carries a rest yaw and the first level undoes it, so the
// world bind pose is identical and only the root's local frame differs. This is the Blender /
// Maya "armature root is rotated" pattern, and it is what any world-space retargeting term has
// to survive.
Skeleton make_yawed_humanoid(f32 root_yaw) {
    std::vector<BoneDesc> descs(kHumanoidBones);
    const Quat yaw = Quat::from_axis_angle(Vec3::unit_z(), root_yaw);
    const auto add = [&descs, &yaw](BoneIndex index, BoneIndex parent, const Vec3& local) {
        descs[index].name = kPlainNames[index];
        descs[index].name_hash = hash_name(kPlainNames[index]);
        descs[index].parent = parent;
        descs[index].bind_local.position = parent == kRoot ? yaw.conjugate().rotate(local) : local;
        descs[index].bind_local.rotation = parent == kRoot ? yaw.conjugate() : Quat::identity();
    };

    add(kRoot, kInvalidBone, {0.0f, 0.0f, 0.0f});
    add(kPelvis, kRoot, {0.0f, 1.0f, 0.0f});
    add(kSpine, kPelvis, {0.0f, 0.2f, 0.0f});
    add(kNeck, kSpine, {0.0f, 0.5f, 0.0f});
    add(kHead, kNeck, {0.0f, 0.2f, 0.0f});
    add(kClavL, kSpine, {0.1f, 0.4f, 0.0f});
    add(kUpperArmL, kClavL, {0.2f, 0.0f, 0.0f});
    add(kLowerArmL, kUpperArmL, {0.3f, 0.0f, 0.0f});
    add(kHandL, kLowerArmL, {0.25f, 0.0f, 0.0f});
    add(kClavR, kSpine, {-0.1f, 0.4f, 0.0f});
    add(kUpperArmR, kClavR, {-0.2f, 0.0f, 0.0f});
    add(kLowerArmR, kUpperArmR, {-0.3f, 0.0f, 0.0f});
    add(kHandR, kLowerArmR, {-0.25f, 0.0f, 0.0f});
    add(kThighL, kPelvis, {0.1f, -0.1f, 0.0f});
    add(kCalfL, kThighL, {0.0f, -0.45f, 0.0f});
    add(kFootL, kCalfL, {0.0f, -0.45f, 0.0f});
    add(kToeL, kFootL, {0.0f, 0.0f, 0.15f});
    add(kThighR, kPelvis, {-0.1f, -0.1f, 0.0f});
    add(kCalfR, kThighR, {0.0f, -0.45f, 0.0f});
    add(kFootR, kCalfR, {0.0f, -0.45f, 0.0f});
    add(kToeR, kFootR, {0.0f, 0.0f, 0.15f});
    descs[kRoot].bind_local.rotation = yaw;

    Skeleton skeleton;
    CHECK(skeleton.build(descs));
    return skeleton;
}

} // namespace

TEST_CASE(ik_copy_solve_never_mutates_the_input_pose) {
    const Skeleton skeleton = make_humanoid();
    const Pose input = bind_pose(skeleton);
    const Vec3 shoulder = position(input, skeleton, kUpperArmL);

    TwoBoneIkSettings settings;
    settings.target = shoulder + Vec3{0.2f, 0.1f, 0.1f};
    settings.pole = shoulder + Vec3{0.0f, 0.4f, 0.0f};

    bool solved = false;
    const Pose result =
        solve_two_bone_pose(input, skeleton, kUpperArmL, kLowerArmL, kHandL, settings, &solved);
    CHECK(solved);
    CHECK(distance(position(result, skeleton, kHandL), settings.target) < 2.0e-3f);
    for (usize bone = 0; bone < skeleton.bone_count(); ++bone) {
        CHECK(matrix_near(rig_global_matrix(input, skeleton, static_cast<BoneIndex>(bone)),
                          rig_global_matrix(bind_pose(skeleton), skeleton, static_cast<BoneIndex>(bone)),
                          0.0f));
    }

    TwoBoneIkSettings noop = settings;
    noop.alpha = 0.0f;
    const Pose unchanged =
        solve_two_bone_pose(input, skeleton, kUpperArmL, kLowerArmL, kHandL, noop, &solved);
    CHECK(solved);
    CHECK(pose_near(unchanged, input, skeleton, 0.0f));
}

TEST_CASE(ik_two_bone_reach_pole_twist_and_degenerate_cases) {
    const Skeleton skeleton = make_humanoid();
    const Pose input = bind_pose(skeleton);
    const Vec3 root = position(input, skeleton, kUpperArmL);
    const f32 l1 = distance(root, position(input, skeleton, kLowerArmL));
    const f32 l2 = distance(position(input, skeleton, kLowerArmL), position(input, skeleton, kHandL));

    // Unreachable targets stop at the reach clamp.
    TwoBoneIkSettings far;
    far.target = root + Vec3{5.0f, 0.0f, 0.0f};
    bool solved = false;
    const Pose clamped = solve_two_bone_pose(input, skeleton, kUpperArmL, kLowerArmL, kHandL, far, &solved);
    CHECK(solved);
    CHECK_NEAR(distance(position(clamped, skeleton, kHandL), root), l1 + l2 - 1.0e-4f, 2.0e-3f);

    // Degenerate target at the chain root fails and leaves the pose untouched.
    TwoBoneIkSettings degenerate;
    degenerate.target = root;
    const Pose failed =
        solve_two_bone_pose(input, skeleton, kUpperArmL, kLowerArmL, kHandL, degenerate, &solved);
    CHECK(!solved);
    CHECK(pose_near(failed, input, skeleton, 0.0f));

    // The pole selects the bend plane.
    TwoBoneIkSettings forward;
    forward.target = root + Vec3{0.22f, 0.0f, 0.2f};
    forward.pole = root + Vec3{0.0f, 0.0f, 1.0f};
    TwoBoneIkSettings backward = forward;
    backward.pole = root + Vec3{0.0f, 0.0f, -1.0f};
    const Pose bent_forward =
        solve_two_bone_pose(input, skeleton, kUpperArmL, kLowerArmL, kHandL, forward, &solved);
    CHECK(solved);
    const Pose bent_backward =
        solve_two_bone_pose(input, skeleton, kUpperArmL, kLowerArmL, kHandL, backward, &solved);
    CHECK(solved);
    const f32 forward_knee_z = position(bent_forward, skeleton, kLowerArmL).z;
    const f32 backward_knee_z = position(bent_backward, skeleton, kLowerArmL).z;
    CHECK(forward_knee_z * backward_knee_z < 0.0f);
    CHECK(std::fabs(forward_knee_z) > 0.02f);
    CHECK(std::fabs(backward_knee_z) > 0.02f);

    // Twist about the root->target axis cannot move the end effector.
    TwoBoneIkSettings twisted = forward;
    twisted.twist = 0.7f;
    const Pose twisted_pose =
        solve_two_bone_pose(input, skeleton, kUpperArmL, kLowerArmL, kHandL, twisted, &solved);
    CHECK(solved);
    CHECK(distance(position(twisted_pose, skeleton, kHandL), position(bent_forward, skeleton, kHandL)) <
          1.0e-4f);
    CHECK(std::fabs(quat_dot(rotation(twisted_pose, skeleton, kHandL),
                             rotation(bent_forward, skeleton, kHandL))) < 0.9999f);
}

TEST_CASE(anim_foot_placement_flat_slope_step_and_no_hit) {
    const Skeleton skeleton = make_humanoid();
    FootPlacement placement;
    REQUIRE(placement.bind(skeleton));
    CHECK(placement.has_left_leg());
    CHECK(placement.has_right_leg());
    CHECK(placement.has_pelvis());

    const Pose input = bind_pose(skeleton);
    const Vec3 left_animated = position(input, skeleton, kFootL);
    const Vec3 right_animated = position(input, skeleton, kFootR);

    // Flat ground: both feet land at sole_height, input is untouched.
    FootPlacementSettings settings;
    settings.sole_height = 0.05f;
    const FootGroundSample left_flat = ground_at(input, skeleton, kFootL, 0.0f);
    const FootGroundSample right_flat = ground_at(input, skeleton, kFootR, 0.0f);
    const FootPlacementReport flat = placement.solve(input, left_flat, right_flat, settings);
    CHECK(flat.finite);
    CHECK(flat.solved_feet == 2);
    CHECK_NEAR(position(flat.pose, skeleton, kFootL).y, 0.05f, 2.0e-3f);
    CHECK_NEAR(position(flat.pose, skeleton, kFootR).y, 0.05f, 2.0e-3f);
    CHECK(pose_near(input, bind_pose(skeleton), skeleton, 0.0f));

    // A step taller than max_step_up is clipped, not teleported.
    FootPlacementSettings step = settings;
    step.max_step_up = 0.20f;
    const FootPlacementReport stepped =
        placement.solve(input, ground_at(input, skeleton, kFootL, 0.8f), right_flat, step);
    CHECK(stepped.left_hit);
    CHECK(stepped.left_solved);
    CHECK_NEAR(stepped.left_offset, 0.20f, 1.0e-3f);
    CHECK_NEAR(position(stepped.pose, skeleton, kFootL).y, left_animated.y + 0.20f, 3.0e-3f);

    // A slope tilts the foot toward the ground normal.
    FootPlacementSettings slope = settings;
    slope.normal_alpha = 1.0f;
    const Vec3 slope_normal = normalize(Vec3{0.35f, 0.9f, 0.0f});
    const FootPlacementReport sloped =
        placement.solve(input, ground_at(input, skeleton, kFootL, 0.10f, slope_normal), right_flat, slope);
    CHECK(sloped.finite);
    const Vec3 foot_up = rotation(sloped.pose, skeleton, kFootL).rotate(Vec3::unit_y());
    CHECK(dot(foot_up, slope_normal) > 0.95f);

    // A miss keeps the animated foot exactly and does not block the other leg.
    FootGroundSample miss;
    miss.hit = false;
    const FootPlacementReport missed = placement.solve(input, miss, right_flat, settings);
    CHECK(missed.finite);
    CHECK(!missed.left_hit);
    CHECK(!missed.left_solved);
    CHECK(missed.right_solved);
    CHECK(distance(position(missed.pose, skeleton, kFootL), left_animated) < 1.0e-6f);
    CHECK_NEAR(position(missed.pose, skeleton, kFootR).y, 0.05f, 2.0e-3f);
    CHECK(distance(right_animated, position(input, skeleton, kFootR)) < 1.0e-9f);
}

TEST_CASE(anim_foot_placement_pelvis_drop_and_low_ground) {
    const Skeleton skeleton = make_humanoid();
    FootPlacement placement;
    REQUIRE(placement.bind(skeleton));
    const Pose input = bind_pose(skeleton);
    const f32 pelvis_before = position(input, skeleton, kPelvis).y;

    FootPlacementSettings settings;
    settings.sole_height = 0.05f;
    settings.max_step_down = 0.8f;
    settings.pelvis_max_drop = 0.30f;
    const FootGroundSample left = ground_at(input, skeleton, kFootL, -0.25f);
    const FootGroundSample right = ground_at(input, skeleton, kFootR, -0.25f);
    const FootPlacementReport report = placement.solve(input, left, right, settings);

    CHECK(report.finite);
    CHECK(report.pelvis_drop > 0.15f);
    CHECK(report.pelvis_drop <= 0.30f + 1.0e-5f);
    CHECK(position(report.pose, skeleton, kPelvis).y < pelvis_before - 0.15f);
    CHECK_NEAR(position(report.pose, skeleton, kFootL).y, -0.20f, 1.2e-2f);
    CHECK_NEAR(position(report.pose, skeleton, kFootR).y, -0.20f, 1.2e-2f);
}

TEST_CASE(anim_foot_placement_is_deterministic_and_guards_nan) {
    const Skeleton skeleton = make_humanoid();
    FootPlacement placement;
    REQUIRE(placement.bind(skeleton));
    const Pose input = bind_pose(skeleton);
    const FootGroundSample left = ground_at(input, skeleton, kFootL, 0.08f, Vec3{0.2f, 0.9f, 0.0f});
    const FootGroundSample right = ground_at(input, skeleton, kFootR, -0.03f);

    const FootPlacementReport first = placement.solve(input, left, right);
    const FootPlacementReport second = placement.solve(input, left, right);
    CHECK(first.finite);
    CHECK(pose_near(first.pose, second.pose, skeleton, 0.0f));

    FootGroundSample bad_left = left;
    bad_left.point.x = std::numeric_limits<f32>::quiet_NaN();
    const FootPlacementReport bad_sample = placement.solve(input, bad_left, right);
    CHECK(!bad_sample.left_hit);
    CHECK(bad_sample.finite);

    Pose bad_pose = input;
    bad_pose.local[kSpine].rotation = Quat{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f, 1.0f};
    const FootPlacementReport bad_input = placement.solve(bad_pose, left, right);
    CHECK(!bad_input.finite);
    CHECK(bad_input.pose.finite());
}

TEST_CASE(anim_retarget_normalized_names_and_round_trip) {
    const Skeleton source = make_humanoid();
    const Skeleton target = make_humanoid(HumanoidOptions{true, true, 1.5f, 1.0f, 1.0f});

    RetargetMap map;
    REQUIRE(map.build_normalized(source, target));
    // Case, namespace, separator and Mixamo segment names all fold away.
    CHECK(map.build_report().exact_name == 0);
    CHECK(map.build_report().normalized_name > 10);
    CHECK(map.build_report().mapped == kHumanoidBones);
    CHECK(map.build_report().unmapped == 0);
    CHECK_NEAR(map.rest_height_scale(), 1.5f, 2.0e-2f);

    Pose source_pose = bind_pose(source);
    source_pose.local[kSpine].rotation = Quat::from_axis_angle(Vec3::unit_z(), 0.25f);
    source_pose.local[kLowerArmL].rotation = Quat::from_axis_angle(Vec3::unit_x(), 0.4f);
    source_pose.local[kThighL].rotation = Quat::from_axis_angle(Vec3::unit_x(), -0.3f);
    source_pose.local[kPelvis].position += Vec3{0.1f, 0.05f, -0.07f};

    RetargetOptions options;
    options.height_scale = 1.0f;
    options.root_motion_scale = 1.0f;
    options.bind_pose_height_scale = true;
    options.copy_bone_translation = true;
    options.preserve_foot_contact = false;

    Pose target_pose = bind_pose(target);
    REQUIRE(map.apply(source_pose, source, target_pose, target, options));
    CHECK(target_pose.finite());
    // The extra target finger stays at its bind pose.
    CHECK(distance(target_pose.local[kFingerL].position, target.bones[kFingerL].bind_local.position) == 0.0f);

    RetargetMap reverse;
    REQUIRE(reverse.build_normalized(target, source));
    RetargetOptions reverse_options;
    reverse_options.height_scale = 1.0f;
    reverse_options.root_motion_scale = 1.0f;
    reverse_options.bind_pose_height_scale = true;
    reverse_options.copy_bone_translation = true;
    reverse_options.preserve_foot_contact = false;

    Pose round_trip = bind_pose(source);
    REQUIRE(reverse.apply(target_pose, target, round_trip, source, reverse_options));
    CHECK(pose_near(round_trip, source_pose, source, 6.0e-3f));

    // Repeated mapping is deterministic.
    Pose repeat = bind_pose(target);
    REQUIRE(map.apply(source_pose, source, repeat, target, options));
    CHECK(pose_near(target_pose, repeat, target, 0.0f));
}

TEST_CASE(anim_retarget_missing_bones_and_nan_guard) {
    const Skeleton source = make_humanoid();

    // A small target with only the trunk: the arms and legs are simply absent.
    std::vector<BoneDesc> descriptions(4);
    const char* names[] = {"root", "pelvis", "spine", "neck"};
    const BoneIndex parents[] = {kInvalidBone, kRoot, kPelvis, kSpine};
    const Vec3 positions[] = {{0.0f, 0.0f, 0.0f}, {0.0f, 1.2f, 0.0f}, {0.0f, 0.2f, 0.0f}, {0.0f, 0.5f, 0.0f}};
    for (usize index = 0; index < descriptions.size(); ++index) {
        descriptions[index].name = names[index];
        descriptions[index].name_hash = hash_name(names[index]);
        descriptions[index].parent = parents[index];
        descriptions[index].bind_local.position = positions[index];
    }
    Skeleton small;
    REQUIRE(small.build(descriptions));

    RetargetMap map;
    REQUIRE(map.build_normalized(source, small));
    CHECK(map.build_report().unmapped > 0);
    CHECK(map.build_report().mapped == 4);

    Pose source_pose = bind_pose(source);
    source_pose.local[kHandL].rotation = Quat::from_axis_angle(Vec3::unit_y(), 0.6f);
    RetargetOptions options;
    options.preserve_foot_contact = false;
    Pose target_pose = bind_pose(small);
    REQUIRE(map.apply(source_pose, source, target_pose, small, options));
    CHECK(target_pose.finite());

    // A non-finite source pose fails closed: the target keeps its bind pose.
    Pose bad = source_pose;
    bad.local[kNeck].rotation = Quat{0.0f, std::numeric_limits<f32>::quiet_NaN(), 0.0f, 1.0f};
    Pose guarded = bind_pose(small);
    CHECK(!map.apply(bad, source, guarded, small, options));
    CHECK(guarded.finite());
    CHECK(pose_near(guarded, bind_pose(small), small, 0.0f));
}

TEST_CASE(anim_ik_retarget_rejects_nonfinite_chain_and_vertical_scale) {
    const Skeleton source = make_humanoid();
    const Skeleton target = make_humanoid();

    IkRetargetChainPair bad;
    bad.source_start = hash_name("thigh_l");
    bad.source_end = hash_name("foot_l");
    bad.target_start = hash_name("thigh_l");
    bad.target_end = hash_name("foot_l");
    bad.extension = std::numeric_limits<f32>::quiet_NaN();

    // A non-finite chain field is skipped at build time instead of producing a
    // NaN goal later.
    IkRetargeter rejected;
    CHECK(!rejected.build_by_name(source, target, std::span<const IkRetargetChainPair>(&bad, 1)));
    CHECK(rejected.chain_count() == 0);

    IkRetargetChainPair good = bad;
    good.extension = 1.0f;
    IkRetargeter retargeter;
    REQUIRE(retargeter.build_by_name(source, target, std::span<const IkRetargetChainPair>(&good, 1)));
    REQUIRE(retargeter.chain_count() == 1);

    const Pose source_pose = bind_pose(source);
    RetargetOptions options;
    options.preserve_foot_contact = false;
    Pose target_pose = bind_pose(target);
    IkRetargetOptions bad_ik;
    bad_ik.enable_ik = true;
    bad_ik.vertical_scale = std::numeric_limits<f32>::quiet_NaN();
    CHECK(!retargeter.apply(source_pose, source, target_pose, target, options, bad_ik));
    CHECK(target_pose.finite());
    CHECK(pose_near(target_pose, bind_pose(target), target, 0.0f));
}

TEST_CASE(anim_retarget_root_motion_scale_and_bind_translation_ratio) {
    const Skeleton source = make_humanoid();
    const Skeleton target = make_humanoid(HumanoidOptions{false, false, 1.5f, 2.0f, 1.0f});

    RetargetMap map;
    REQUIRE(map.build_normalized(source, target));
    const f32 height_ratio = map.rest_height_scale();
    const f32 thigh_ratio =
        length(target.bones[kThighL].bind_local.position) / length(source.bones[kThighL].bind_local.position);

    Pose source_pose = bind_pose(source);
    source_pose.local[kRoot].position += Vec3{0.5f, 0.2f, -0.25f};
    source_pose.local[kThighL].position += Vec3{0.1f, 0.0f, 0.0f};

    RetargetOptions options;
    options.height_scale = 2.0f;
    options.root_motion_scale = 3.0f;
    options.bind_pose_height_scale = true;
    options.copy_bone_translation = true;
    options.preserve_foot_contact = false;

    Pose target_pose = bind_pose(target);
    REQUIRE(map.apply(source_pose, source, target_pose, target, options));

    // XZ uses root_motion_scale 3; Y uses height_scale 2 * the bind stature
    // ratio (legs change stature here, so the ratio is read from the map).
    CHECK_NEAR(target_pose.local[kRoot].position.x, 1.5f, 1.0e-4f);
    CHECK_NEAR(target_pose.local[kRoot].position.y, 0.2f * 2.0f * height_ratio, 1.0e-4f);
    CHECK_NEAR(target_pose.local[kRoot].position.z, -0.75f, 1.0e-4f);

    // The thigh's bind translation is longer in the target, so the source
    // +0.1 X delta is scaled by the bind-pose length ratio in the rest frame.
    const Vec3 thigh_delta = target_pose.local[kThighL].position - target.bones[kThighL].bind_local.position;
    CHECK_NEAR(thigh_delta.x, 0.1f * thigh_ratio, 1.0e-4f);
    CHECK_NEAR(thigh_delta.y, 0.0f, 1.0e-4f);
}

TEST_CASE(anim_retarget_translation_lands_in_the_target_rest_frame) {
    // Every translation this module writes is authored in one rest frame and consumed in
    // another, so it has to be rotated through model space. It was not: the root/hips paths
    // scaled the source-local delta and wrote it straight into the target local slot, and the
    // foot-contact correction - a model-space height by construction - was added to the local
    // Y. A target whose root carries a 90 degree rest yaw (the Blender/Maya armature-root
    // pattern) therefore put every one of them on the wrong axis: measured before the fix, a
    // 0.30 rise landed as (-0.30, 0, 0), and a +0.20 pelvis step landed as (0, +0.20, 0).
    const Skeleton source = make_humanoid();
    const Pose source_rest = bind_pose(source);

    for (const f32 root_yaw : {0.0f, 1.5707964f}) {
        const Skeleton target = make_yawed_humanoid(root_yaw);
        const Pose target_rest = bind_pose(target);
        // The yaw only changes the root's local frame: the world bind pose is unchanged.
        CHECK(distance(position(target_rest, target, kPelvis), position(source_rest, source, kPelvis)) < 1.0e-5f);
        CHECK(distance(position(target_rest, target, kFootL), position(source_rest, source, kFootL)) < 1.0e-5f);

        // Foot contact: the correction is a world height, so the pelvis has to rise in world Y.
        {
            RetargetMap map;
            REQUIRE(map.build_by_name(source, target));
            REQUIRE(map.add_foot_contact(source, target, "foot_l", "foot_l"));
            REQUIRE(map.add_foot_contact(source, target, "foot_r", "foot_r"));

            Pose lifted = source_rest;
            lifted.local[kRoot].position += Vec3{0.0f, 0.30f, 0.0f};

            RetargetOptions options;
            options.copy_root_translation = false;
            options.copy_hips_translation = false;
            options.preserve_foot_contact = true;
            options.target_root_name = hash_name("pelvis");
            const u8 contact[] = {1u, 1u};

            Pose out = target_rest;
            REQUIRE(map.apply(lifted, source, out, target, options, std::span<const u8>(contact, 2)));
            const Vec3 delta = position(out, target, kPelvis) - position(target_rest, target, kPelvis);
            CHECK_NEAR(delta.x, 0.0f, 1.0e-4f);
            CHECK_NEAR(delta.y, 0.30f, 1.0e-4f);
            CHECK_NEAR(delta.z, 0.0f, 1.0e-4f);
        }

        // Hips translation: a source +X pelvis step stays +X in world.
        {
            RetargetMap map;
            REQUIRE(map.build_by_name(source, target));
            Pose moved = source_rest;
            moved.local[kPelvis].position += Vec3{0.20f, 0.0f, 0.0f};

            RetargetOptions options;
            options.copy_root_translation = false;
            options.copy_hips_translation = true;
            options.preserve_foot_contact = false;
            Pose out = target_rest;
            REQUIRE(map.apply(moved, source, out, target, options));
            const Vec3 delta = position(out, target, kPelvis) - position(target_rest, target, kPelvis);
            CHECK_NEAR(delta.x, 0.20f, 1.0e-4f);
            CHECK_NEAR(delta.y, 0.0f, 1.0e-4f);
            CHECK_NEAR(delta.z, 0.0f, 1.0e-4f);
        }

        // Root translation follows the same rule.
        {
            RetargetMap map;
            REQUIRE(map.build_by_name(source, target));
            Pose moved = source_rest;
            moved.local[kRoot].position += Vec3{0.0f, 0.0f, 0.40f};

            RetargetOptions options;
            options.copy_root_translation = true;
            options.copy_hips_translation = false;
            options.preserve_foot_contact = false;
            Pose out = target_rest;
            REQUIRE(map.apply(moved, source, out, target, options));
            const Vec3 delta = position(out, target, kRoot) - position(target_rest, target, kRoot);
            CHECK_NEAR(delta.x, 0.0f, 1.0e-4f);
            CHECK_NEAR(delta.y, 0.0f, 1.0e-4f);
            CHECK_NEAR(delta.z, 0.40f, 1.0e-4f);
        }
    }
}

TEST_CASE(anim_retarget_time_fails_closed_on_non_finite_input) {
    // retarget_time() documents "normalized is clamped to [0, 1]", but clamp() passes NaN
    // through and an infinite duration times a valid time is still infinite, so both ends
    // handed the sampler a non-finite time and turned the whole sampled pose into NaN.
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const f32 inf = std::numeric_limits<f32>::infinity();

    CHECK_NEAR(retarget_time(nan, 1.0f, false), 0.0f, 0.0f);
    CHECK_NEAR(retarget_time(nan, 1.0f, true), 0.0f, 0.0f);
    CHECK_NEAR(retarget_time(0.5f, inf, false), 0.0f, 0.0f);
    CHECK_NEAR(retarget_time(0.5f, nan, false), 0.0f, 0.0f);
    CHECK_NEAR(retarget_time(inf, 1.0f, false), 1.0f, 1.0e-6f);
    CHECK_NEAR(retarget_time(-inf, 1.0f, false), 0.0f, 1.0e-6f);

    // The documented behaviour is unchanged for finite inputs.
    CHECK_NEAR(retarget_time(0.5f, 2.0f, false), 1.0f, 1.0e-6f);
    CHECK_NEAR(retarget_time(1.0f, 2.0f, true), 0.0f, 1.0e-6f);
    CHECK_NEAR(retarget_time(2.0f, 2.0f, false), 2.0f, 1.0e-6f);
    CHECK_NEAR(retarget_time(0.5f, 0.0f, false), 0.0f, 0.0f);
    CHECK_NEAR(retarget_time(0.5f, -1.0f, false), 0.0f, 0.0f);

    // A NaN time through the clip helper keeps the target at its bind pose instead of NaN.
    const Skeleton source = make_humanoid();
    const Skeleton target = make_humanoid();
    RetargetMap map;
    REQUIRE(map.build_by_name(source, target));
    Clip clip;
    clip.name = "nan_time";
    clip.duration = 1.0f;
    clip.root_bone = kRoot;
    Track track;
    track.bone = kSpine;
    track.path = TrackPath::Rotation;
    track.interpolation = Interpolation::Linear;
    track.times = {0.0f, 1.0f};
    track.values = {Vec4{0.0f, 0.0f, 0.0f, 1.0f}, Vec4{0.0f, 0.0f, 0.3826834f, 0.9238795f}};
    clip.tracks.push_back(track);

    Pose out = bind_pose(target);
    RetargetOptions options;
    options.preserve_foot_contact = false;
    CHECK(retarget_sample_clip(clip, source, nan, target, map, options, out));
    CHECK(out.finite());
    CHECK(pose_near(out, bind_pose(target), target, 1.0e-6f));
}
