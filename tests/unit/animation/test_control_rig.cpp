#include <cmath>
#include <limits>
#include <vector>

#include "whale/animation/ControlRig.h"
#include "whale/animation/Ik.h"
#include "whale/animation/Player.h"
#include "whale/animation/Retarget.h"
#include "whale/animation/Sampler.h"
#include "test_framework.h"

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
    kProp,
    kBoneCount,
};

struct LocalBone {
    const char* name;
    BoneIndex parent;
    Vec3 position;
};

std::vector<std::string_view> name_list(std::initializer_list<std::string_view> names) {
    return std::vector<std::string_view>(names.begin(), names.end());
}

Skeleton make_humanoid(f32 scale = 1.0f, f32 leg_scale = 1.0f) {
    std::vector<BoneDesc> descs(kBoneCount);
    const auto add = [&descs, scale](BoneIndex index, const char* name, BoneIndex parent,
                                     const Vec3& position) {
        descs[index].name_hash = hash_name(name);
        descs[index].parent = parent;
        descs[index].bind_local.position = position * scale;
    };
    add(kRoot, "root", kInvalidBone, {0.0f, 0.0f, 0.0f});
    add(kPelvis, "pelvis", kRoot, {0.0f, 1.0f, 0.0f});
    add(kSpine, "spine", kPelvis, {0.0f, 0.2f, 0.0f});
    add(kNeck, "neck", kSpine, {0.0f, 0.5f, 0.0f});
    add(kHead, "head", kNeck, {0.0f, 0.2f, 0.0f});
    add(kClavL, "clavicle_l", kSpine, {0.1f, 0.4f, 0.0f});
    add(kUpperArmL, "upperarm_l", kClavL, {0.2f, 0.0f, 0.0f});
    add(kLowerArmL, "lowerarm_l", kUpperArmL, {0.3f, 0.0f, 0.0f});
    add(kHandL, "hand_l", kLowerArmL, {0.25f, 0.0f, 0.0f});
    add(kClavR, "clavicle_r", kSpine, {-0.1f, 0.4f, 0.0f});
    add(kUpperArmR, "upperarm_r", kClavR, {-0.2f, 0.0f, 0.0f});
    add(kLowerArmR, "lowerarm_r", kUpperArmR, {-0.3f, 0.0f, 0.0f});
    add(kHandR, "hand_r", kLowerArmR, {-0.25f, 0.0f, 0.0f});
    descs[kThighL].name_hash = hash_name("thigh_l");
    descs[kThighL].parent = kPelvis;
    descs[kThighL].bind_local.position = Vec3{0.1f, -0.1f * leg_scale, 0.0f} * scale;
    descs[kCalfL].name_hash = hash_name("calf_l");
    descs[kCalfL].parent = kThighL;
    descs[kCalfL].bind_local.position = Vec3{0.0f, -0.45f * leg_scale, 0.0f} * scale;
    descs[kFootL].name_hash = hash_name("foot_l");
    descs[kFootL].parent = kCalfL;
    descs[kFootL].bind_local.position = Vec3{0.0f, -0.45f * leg_scale, 0.0f} * scale;
    descs[kToeL].name_hash = hash_name("toe_l");
    descs[kToeL].parent = kFootL;
    descs[kToeL].bind_local.position = Vec3{0.0f, 0.0f, 0.15f} * scale;
    descs[kThighR].name_hash = hash_name("thigh_r");
    descs[kThighR].parent = kPelvis;
    descs[kThighR].bind_local.position = Vec3{-0.1f, -0.1f * leg_scale, 0.0f} * scale;
    descs[kCalfR].name_hash = hash_name("calf_r");
    descs[kCalfR].parent = kThighR;
    descs[kCalfR].bind_local.position = Vec3{0.0f, -0.45f * leg_scale, 0.0f} * scale;
    descs[kFootR].name_hash = hash_name("foot_r");
    descs[kFootR].parent = kCalfR;
    descs[kFootR].bind_local.position = Vec3{0.0f, -0.45f * leg_scale, 0.0f} * scale;
    descs[kToeR].name_hash = hash_name("toe_r");
    descs[kToeR].parent = kFootR;
    descs[kToeR].bind_local.position = Vec3{0.0f, 0.0f, 0.15f} * scale;
    add(kProp, "prop", kRoot, {1.0f, 1.0f, 0.0f});

    Skeleton skeleton;
    CHECK(skeleton.build(descs));
    return skeleton;
}

Pose bind_pose(const Skeleton& skeleton) {
    Pose pose;
    pose.reset_to_bind(skeleton);
    return pose;
}

Vec3 bone_position(const Pose& pose, const Skeleton& skeleton, BoneIndex bone) {
    return rig_global_position(pose, skeleton, bone);
}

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

f32 angle_between(const Vec3& a, const Vec3& b) {
    const f32 denominator = length(a) * length(b);
    if (denominator < 1.0e-6f) {
        return 0.0f;
    }
    return std::acos(clamp(dot(a, b) / denominator, -1.0f, 1.0f));
}

bool matrix_near(const Mat4& a, const Mat4& b, f32 epsilon) {
    for (usize index = 0; index < 16; ++index) {
        if (std::fabs(a.m[index] - b.m[index]) > epsilon) {
            return false;
        }
    }
    return true;
}

Skeleton make_arm_skeleton() {
    return make_humanoid();
}

struct GroundState {
    int mode = 0;
};

bool ground_query(void* user, const Vec3& foot, u8 /*foot_index*/, Vec3& point, Vec3& normal) {
    const GroundState* state = static_cast<const GroundState*>(user);
    f32 height = 0.0f;
    switch (state->mode) {
    case 1:
        height = foot.x > 0.0f ? 0.15f : 0.0f;
        break;
    case 2:
        height = 0.05f * std::sin(foot.x * 4.0f) + 0.03f * std::cos(foot.z * 3.0f);
        break;
    case 3:
        height = -0.3f;
        break;
    default:
        height = 0.0f;
        break;
    }
    point = {foot.x, height, foot.z};
    normal = Vec3::unit_y();
    return true;
}

} // namespace

TEST_CASE(control_rig_chain_validation_and_accessors) {
    const Skeleton skeleton = make_arm_skeleton();
    RigAsset asset;
    const auto arm_names = name_list({"upperarm_l", "lowerarm_l", "hand_l"});
    const u16 arm = asset.add_chain("arm_l", arm_names);
    CHECK(arm != kInvalidRigChain);
    CHECK(asset.finalize(skeleton));
    CHECK(asset.compatible(skeleton));
    const RigChain* chain = asset.find_chain("arm_l");
    REQUIRE(chain != nullptr);
    CHECK(chain->count == 3);
    CHECK(chain->bones[0] == kUpperArmL);
    CHECK(chain->bones[1] == kLowerArmL);
    CHECK(chain->bones[2] == kHandL);
    CHECK_NEAR(chain->lengths[0], 0.3f, 1.0e-5f);
    CHECK_NEAR(chain->lengths[1], 0.25f, 1.0e-5f);

    RigAsset short_chain;
    const auto neck_head = name_list({"neck", "head"});
    CHECK(short_chain.add_chain("neck_head", neck_head) != kInvalidRigChain);
    CHECK(short_chain.finalize(skeleton));
    CHECK(short_chain.find_chain("neck_head") != nullptr);
    CHECK(short_chain.find_chain("neck_head")->count == 2);

    RigAsset long_chain;
    const auto spine_names = name_list({"root", "pelvis", "spine", "neck", "head"});
    CHECK(long_chain.add_chain("spine", spine_names) != kInvalidRigChain);
    CHECK(long_chain.finalize(skeleton));
    CHECK(long_chain.find_chain("spine") != nullptr);
    CHECK(long_chain.find_chain("spine")->count == 5);

    Pose pose = bind_pose(skeleton);
    const Transform local = rig_local_transform(pose, kHandL);
    CHECK_NEAR(local.position.x, 0.25f, 1.0e-6f);
    CHECK_NEAR(bone_position(pose, skeleton, kHandL).x, 0.85f, 1.0e-5f);
    CHECK_NEAR(bone_position(pose, skeleton, kHandL).y, 1.6f, 1.0e-5f);

    RigAsset non_contiguous;
    const auto bad_order = name_list({"upperarm_l", "hand_l", "lowerarm_l"});
    non_contiguous.add_chain("bad", bad_order);
    CHECK(!non_contiguous.finalize(skeleton));

    RigAsset missing;
    const auto missing_names = name_list({"upperarm_l", "missing_bone"});
    missing.add_chain("missing", missing_names);
    CHECK(!missing.finalize(skeleton));

    RigAsset too_long;
    const auto six = name_list({"root", "pelvis", "spine", "neck", "head", "hand_l"});
    CHECK(too_long.add_chain("six", six) == kInvalidRigChain);
    RigAsset too_short;
    const auto one = name_list({"root"});
    CHECK(too_short.add_chain("one", one) == kInvalidRigChain);
}

TEST_CASE(control_rig_two_bone_reachable_hits_target) {
    const Skeleton skeleton = make_arm_skeleton();
    Pose pose = bind_pose(skeleton);
    const Vec3 root = bone_position(pose, skeleton, kUpperArmL);
    const Vec3 target = root + Vec3{0.2f, 0.05f, 0.18f};
    const Vec3 pole = root + Vec3{0.0f, 1.0f, 0.0f};

    TwoBoneIkSettings settings;
    settings.target = target;
    settings.pole = pole;
    CHECK(solve_two_bone(pose, skeleton, kUpperArmL, kLowerArmL, kHandL, settings));
    const Vec3 end = bone_position(pose, skeleton, kHandL);
    CHECK(distance(end, target) < 1.0e-3f);
    // Pole +Y keeps the elbow on the upper side of the root->target line.
    const Vec3 elbow = bone_position(pose, skeleton, kLowerArmL);
    CHECK(elbow.y > root.y + 0.02f);
}

TEST_CASE(control_rig_two_bone_reach_clamp_and_stretch) {
    const Skeleton skeleton = make_arm_skeleton();
    Pose pose = bind_pose(skeleton);
    const Vec3 root = bone_position(pose, skeleton, kUpperArmL);

    TwoBoneIkSettings no_stretch;
    no_stretch.target = root + Vec3{5.0f, 0.0f, 0.0f};
    no_stretch.pole = root + Vec3{0.0f, 1.0f, 0.0f};
    CHECK(solve_two_bone(pose, skeleton, kUpperArmL, kLowerArmL, kHandL, no_stretch));
    CHECK_NEAR(distance(bone_position(pose, skeleton, kHandL), root), 0.55f, 2.0e-3f);

    Pose stretched_pose = bind_pose(skeleton);
    TwoBoneIkSettings stretched = no_stretch;
    stretched.allow_stretch = true;
    stretched.stretch_max = 1.25f;
    CHECK(solve_two_bone(stretched_pose, skeleton, kUpperArmL, kLowerArmL, kHandL, stretched));
    CHECK_NEAR(distance(bone_position(stretched_pose, skeleton, kHandL), root), 0.55f * 1.25f, 3.0e-3f);

    Pose reachable_pose = bind_pose(skeleton);
    TwoBoneIkSettings reachable = no_stretch;
    reachable.target = root + Vec3{0.5f, 0.0f, 0.0f};
    reachable.allow_stretch = true;
    reachable.stretch_max = 1.25f;
    CHECK(solve_two_bone(reachable_pose, skeleton, kUpperArmL, kLowerArmL, kHandL, reachable));
    CHECK(distance(bone_position(reachable_pose, skeleton, kHandL), reachable.target) < 1.0e-3f);
}

TEST_CASE(control_rig_two_bone_pole_and_alpha) {
    const Skeleton skeleton = make_arm_skeleton();
    const Vec3 root = bone_position(bind_pose(skeleton), skeleton, kUpperArmL);
    const Vec3 target = root + Vec3{0.35f, 0.0f, 0.0f};

    Pose up = bind_pose(skeleton);
    TwoBoneIkSettings up_settings;
    up_settings.target = target;
    up_settings.pole = root + Vec3{0.0f, 1.0f, 0.0f};
    up_settings.alpha = 1.0f;
    CHECK(solve_two_bone(up, skeleton, kUpperArmL, kLowerArmL, kHandL, up_settings));

    Pose down = bind_pose(skeleton);
    TwoBoneIkSettings down_settings = up_settings;
    down_settings.pole = root + Vec3{0.0f, -1.0f, 0.0f};
    CHECK(solve_two_bone(down, skeleton, kUpperArmL, kLowerArmL, kHandL, down_settings));

    const Vec3 up_elbow = bone_position(up, skeleton, kLowerArmL);
    const Vec3 down_elbow = bone_position(down, skeleton, kLowerArmL);
    CHECK(up_elbow.y > root.y);
    CHECK(down_elbow.y < root.y);

    Pose half = bind_pose(skeleton);
    TwoBoneIkSettings half_settings = up_settings;
    half_settings.alpha = 0.5f;
    CHECK(solve_two_bone(half, skeleton, kUpperArmL, kLowerArmL, kHandL, half_settings));
    const f32 bind_distance = distance(bone_position(bind_pose(skeleton), skeleton, kHandL), target);
    const f32 half_distance = distance(bone_position(half, skeleton, kHandL), target);
    const f32 full_distance = distance(bone_position(up, skeleton, kHandL), target);
    CHECK(half_distance < bind_distance);
    CHECK(half_distance > full_distance);
    CHECK(half_distance > 1.0e-3f);

    Pose zero = bind_pose(skeleton);
    const Vec3 zero_before = bone_position(zero, skeleton, kHandL);
    TwoBoneIkSettings zero_settings = up_settings;
    zero_settings.alpha = 0.0f;
    CHECK(solve_two_bone(zero, skeleton, kUpperArmL, kLowerArmL, kHandL, zero_settings));
    CHECK(distance(bone_position(zero, skeleton, kHandL), zero_before) < 1.0e-6f);
}

TEST_CASE(control_rig_two_bone_twist_preserves_end_position) {
    const Skeleton skeleton = make_arm_skeleton();
    Pose pose = bind_pose(skeleton);
    const Vec3 root = bone_position(pose, skeleton, kUpperArmL);
    TwoBoneIkSettings settings;
    settings.target = root + Vec3{0.3f, 0.1f, 0.1f};
    settings.pole = root + Vec3{0.0f, 1.0f, 0.0f};
    settings.alpha = 1.0f;
    CHECK(solve_two_bone(pose, skeleton, kUpperArmL, kLowerArmL, kHandL, settings));
    const Vec3 end_before = bone_position(pose, skeleton, kHandL);
    const Quat rotation_before = global_rotation(pose, skeleton, kHandL);

    settings.twist = 1.1f;
    CHECK(solve_two_bone(pose, skeleton, kUpperArmL, kLowerArmL, kHandL, settings));
    const Vec3 end_after = bone_position(pose, skeleton, kHandL);
    const Quat rotation_after = global_rotation(pose, skeleton, kHandL);
    CHECK(distance(end_before, end_after) < 1.0e-4f);
    CHECK(std::fabs(quat_dot(rotation_before, rotation_after)) < 0.999f);
}

TEST_CASE(control_rig_foot_ik_flat_and_normal_tilt) {
    const Skeleton skeleton = make_arm_skeleton();
    Pose pose = bind_pose(skeleton);
    const Vec3 foot = bone_position(pose, skeleton, kFootL);
    const Quat foot_rotation = global_rotation(pose, skeleton, kFootL);

    FootIkSettings settings;
    settings.target = foot + Vec3{0.0f, 0.12f, 0.0f};
    settings.ground_normal = Vec3::unit_y();
    settings.normal_alpha = 0.0f;
    settings.alpha = 1.0f;
    CHECK(solve_foot_ik(pose, skeleton, kThighL, kCalfL, kFootL, settings));
    CHECK(distance(bone_position(pose, skeleton, kFootL), settings.target) < 1.5e-3f);
    CHECK(std::fabs(quat_dot(foot_rotation, global_rotation(pose, skeleton, kFootL))) > 0.999f);

    Pose tilted = bind_pose(skeleton);
    FootIkSettings slope = settings;
    slope.target = bone_position(tilted, skeleton, kFootL) + Vec3{0.0f, 0.05f, 0.0f};
    slope.ground_normal = normalize(Vec3{0.35f, 0.9f, 0.0f});
    slope.normal_alpha = 1.0f;
    CHECK(solve_foot_ik(tilted, skeleton, kThighL, kCalfL, kFootL, slope));
    const Vec3 foot_up =
        global_rotation(tilted, skeleton, kFootL).rotate(Vec3::unit_y());
    CHECK(dot(foot_up, slope.ground_normal) > 0.95f);
}

TEST_CASE(control_rig_foot_ops_flat_step_and_uneven) {
    const Skeleton skeleton = make_arm_skeleton();
    RigAsset asset;
    const auto left_names = name_list({"thigh_l", "calf_l", "foot_l"});
    const auto right_names = name_list({"thigh_r", "calf_r", "foot_r"});
    const u16 left = asset.add_chain("leg_l", left_names);
    const u16 right = asset.add_chain("leg_r", right_names);
    asset.add_foot(left, 0, {0.0f, 0.08f, 0.0f}, Vec3::unit_y(), 1.0f, "pelvis", 0.0f, 1.0f);
    asset.add_foot(right, 1, {0.0f, 0.08f, 0.0f}, Vec3::unit_y(), 1.0f, "pelvis", 0.0f, 1.0f);
    CHECK(asset.finalize(skeleton));

    for (int mode = 0; mode <= 2; ++mode) {
        GroundState state{mode};
        ControlRig rig;
        CHECK(rig.bind(&asset, &skeleton));
        rig.set_ground_query(ground_query, &state);
        Pose pose = bind_pose(skeleton);
        CHECK(rig.apply(pose, 1.0f / 60.0f));
        const Vec3 left_foot = bone_position(pose, skeleton, kFootL);
        const Vec3 right_foot = bone_position(pose, skeleton, kFootR);
        if (mode == 0) {
            CHECK_NEAR(left_foot.y, 0.08f, 2.0e-3f);
            CHECK_NEAR(right_foot.y, 0.08f, 2.0e-3f);
        } else if (mode == 1) {
            CHECK_NEAR(left_foot.y, 0.23f, 2.0e-3f);
            CHECK_NEAR(right_foot.y, 0.08f, 2.0e-3f);
        } else {
            const f32 left_ground = 0.05f * std::sin(0.1f * 4.0f) + 0.03f;
            const f32 right_ground = 0.05f * std::sin(-0.1f * 4.0f) + 0.03f;
            CHECK_NEAR(left_foot.y, left_ground + 0.08f, 3.0e-3f);
            CHECK_NEAR(right_foot.y, right_ground + 0.08f, 3.0e-3f);
        }
    }
}

TEST_CASE(control_rig_foot_pelvis_drop_reaches_low_ground) {
    const Skeleton skeleton = make_arm_skeleton();
    RigAsset asset;
    const auto left_names = name_list({"thigh_l", "calf_l", "foot_l"});
    const auto right_names = name_list({"thigh_r", "calf_r", "foot_r"});
    const u16 left = asset.add_chain("leg_l", left_names);
    const u16 right = asset.add_chain("leg_r", right_names);
    asset.add_foot(left, 0, {0.0f, 0.08f, 0.0f}, Vec3::unit_y(), 1.0f, "pelvis", 0.5f, 1.0f);
    asset.add_foot(right, 1, {0.0f, 0.08f, 0.0f}, Vec3::unit_y(), 1.0f, "pelvis", 0.5f, 1.0f);
    CHECK(asset.finalize(skeleton));

    GroundState state{3};
    ControlRig rig;
    CHECK(rig.bind(&asset, &skeleton));
    rig.set_ground_query(ground_query, &state);
    Pose pose = bind_pose(skeleton);
    const f32 pelvis_before = bone_position(pose, skeleton, kPelvis).y;
    CHECK(rig.apply(pose, 1.0f / 60.0f));
    CHECK(bone_position(pose, skeleton, kPelvis).y < pelvis_before - 0.1f);
    CHECK_NEAR(bone_position(pose, skeleton, kFootL).y, -0.22f, 6.0e-3f);
    CHECK_NEAR(bone_position(pose, skeleton, kFootR).y, -0.22f, 6.0e-3f);
}

TEST_CASE(control_rig_foot_two_foot_order_is_stable) {
    const Skeleton skeleton = make_arm_skeleton();
    const auto left_names = name_list({"thigh_l", "calf_l", "foot_l"});
    const auto right_names = name_list({"thigh_r", "calf_r", "foot_r"});

    RigAsset forward;
    const u16 left_forward = forward.add_chain("leg_l", left_names);
    const u16 right_forward = forward.add_chain("leg_r", right_names);
    forward.add_foot(left_forward, 0, {0.0f, 0.06f, 0.0f}, Vec3::unit_y(), 1.0f, "pelvis", 0.2f, 1.0f);
    forward.add_foot(right_forward, 1, {0.0f, 0.06f, 0.0f}, Vec3::unit_y(), 1.0f, "pelvis", 0.2f, 1.0f);
    CHECK(forward.finalize(skeleton));

    RigAsset reverse;
    const u16 left_reverse = reverse.add_chain("leg_l", left_names);
    const u16 right_reverse = reverse.add_chain("leg_r", right_names);
    reverse.add_foot(right_reverse, 1, {0.0f, 0.06f, 0.0f}, Vec3::unit_y(), 1.0f, "pelvis", 0.2f, 1.0f);
    reverse.add_foot(left_reverse, 0, {0.0f, 0.06f, 0.0f}, Vec3::unit_y(), 1.0f, "pelvis", 0.2f, 1.0f);
    CHECK(reverse.finalize(skeleton));

    GroundState state{1};
    Pose first = bind_pose(skeleton);
    Pose second = bind_pose(skeleton);
    ControlRig rig_forward;
    CHECK(rig_forward.bind(&forward, &skeleton));
    rig_forward.set_ground_query(ground_query, &state);
    CHECK(rig_forward.apply(first, 1.0f / 60.0f));
    CHECK(rig_forward.apply(second, 1.0f / 60.0f));
    for (usize bone = 0; bone < skeleton.bone_count(); ++bone) {
        CHECK(matrix_near(rig_global_matrix(first, skeleton, static_cast<BoneIndex>(bone)),
                          rig_global_matrix(second, skeleton, static_cast<BoneIndex>(bone)), 1.0e-6f));
    }

    Pose reversed = bind_pose(skeleton);
    ControlRig rig_reverse;
    CHECK(rig_reverse.bind(&reverse, &skeleton));
    rig_reverse.set_ground_query(ground_query, &state);
    CHECK(rig_reverse.apply(reversed, 1.0f / 60.0f));
    CHECK_NEAR(bone_position(reversed, skeleton, kFootL).y, 0.21f, 2.0e-3f);
    CHECK_NEAR(bone_position(reversed, skeleton, kFootR).y, 0.06f, 2.0e-3f);
}

TEST_CASE(control_rig_look_at_distribution_and_limits) {
    const Skeleton skeleton = make_arm_skeleton();
    Pose pose = bind_pose(skeleton);
    RigAsset asset;
    const auto look_names = name_list({"neck", "head"});
    const u16 look_chain = asset.add_chain("look", look_names);
    const Vec3 head_position = bone_position(pose, skeleton, kHead);
    const Vec3 target = head_position + Vec3{1.0f, 0.0f, 0.0f};
    const u16 look = asset.add_look_at(look_chain, target, Vec3{0.0f, 0.0f, 1.0f}, 0.5f, {}, 1.0f);
    CHECK(look != 0xFFFFu);
    CHECK(asset.finalize(skeleton));

    ControlRig rig;
    CHECK(rig.bind(&asset, &skeleton));
    const Vec3 base_forward = global_rotation(pose, skeleton, kHead).rotate(Vec3::unit_z());
    CHECK(rig.apply(pose, 1.0f / 60.0f));
    const Vec3 clamped_forward = global_rotation(pose, skeleton, kHead).rotate(Vec3::unit_z());
    const Vec3 target_direction = normalize(target - head_position);
    const f32 clamped_angle = angle_between(base_forward, clamped_forward);
    const f32 target_angle = angle_between(base_forward, target_direction);
    CHECK(clamped_angle > 1.0e-3f);
    CHECK(clamped_angle <= 0.5f + 2.0e-3f);
    CHECK(target_angle > clamped_angle);
    CHECK(std::fabs(quat_dot(Quat::identity(), pose.local[kNeck].rotation)) < 0.9999f);
    CHECK(std::fabs(quat_dot(Quat::identity(), pose.local[kHead].rotation)) < 0.9999f);

    Pose half = bind_pose(skeleton);
    ControlRig half_rig;
    CHECK(half_rig.bind(&asset, &skeleton));
    half_rig.set_weight(look, 0.5f);
    CHECK(half_rig.apply(half, 1.0f / 60.0f));
    const Vec3 half_forward = global_rotation(half, skeleton, kHead).rotate(Vec3::unit_z());
    CHECK_NEAR(angle_between(base_forward, half_forward), clamped_angle * 0.5f, 3.0e-2f);

    RigAsset exact_asset;
    const u16 exact_chain = exact_asset.add_chain("look", look_names);
    exact_asset.add_look_at(exact_chain, target, Vec3{0.0f, 0.0f, 1.0f}, 0.0f, {}, 1.0f);
    CHECK(exact_asset.finalize(skeleton));
    ControlRig exact_rig;
    CHECK(exact_rig.bind(&exact_asset, &skeleton));
    Pose exact = bind_pose(skeleton);
    CHECK(exact_rig.apply(exact, 1.0f / 60.0f));
    const Vec3 exact_forward = global_rotation(exact, skeleton, kHead).rotate(Vec3::unit_z());
    CHECK(angle_between(exact_forward, target_direction) < 2.0e-2f);
}

TEST_CASE(control_rig_parent_constraint_preserves_bind_offset) {
    const Skeleton skeleton = make_arm_skeleton();
    Pose pose = bind_pose(skeleton);
    const Mat4 hand_bind = rig_global_matrix(pose, skeleton, kHandL);
    const Mat4 prop_bind = rig_global_matrix(pose, skeleton, kProp);
    const Mat4 bind_offset = hand_bind.inverse() * prop_bind;

    RigAsset asset;
    const u16 parent = asset.add_parent("hand_l", "prop");
    CHECK(parent != 0xFFFFu);
    CHECK(asset.finalize(skeleton));
    ControlRig rig;
    CHECK(rig.bind(&asset, &skeleton));

    pose.local[kHandL].position += Vec3{0.0f, 0.2f, 0.0f};
    pose.local[kHandL].rotation = Quat::from_axis_angle(Vec3::unit_z(), 0.3f);
    CHECK(rig.apply(pose, 1.0f / 60.0f));
    const Mat4 hand_now = rig_global_matrix(pose, skeleton, kHandL);
    const Mat4 prop_now = rig_global_matrix(pose, skeleton, kProp);
    CHECK(matrix_near(hand_now.inverse() * prop_now, bind_offset, 2.0e-4f));

    Pose disabled = bind_pose(skeleton);
    disabled.local[kHandL].position += Vec3{0.0f, 0.2f, 0.0f};
    ControlRig disabled_rig;
    CHECK(disabled_rig.bind(&asset, &skeleton));
    disabled_rig.set_enabled(parent, false);
    CHECK(!disabled_rig.apply(disabled, 1.0f / 60.0f));
    CHECK_NEAR(bone_position(disabled, skeleton, kProp).y, 1.0f, 1.0e-5f);
}

TEST_CASE(control_rig_transform_filter_and_aim) {
    const Skeleton skeleton = make_arm_skeleton();
    RigAsset asset;
    const u16 copy = asset.add_transform("hand_l", "prop", Transform{},
                                          RigAxisFilter::X, RigAxisFilter::None, RigAxisFilter::None);
    const Vec3 head_position = bone_position(bind_pose(skeleton), skeleton, kHead);
    const Vec3 aim_target = head_position + Vec3{0.4f, 0.0f, 0.7f};
    const u16 aim = asset.add_aim("head", aim_target, Vec3{0.0f, 0.0f, 1.0f}, 0.0f, 0.0f, 1.0f);
    CHECK(copy != 0xFFFFu);
    CHECK(aim != 0xFFFFu);
    CHECK(asset.finalize(skeleton));

    ControlRig rig;
    CHECK(rig.bind(&asset, &skeleton));
    Pose pose = bind_pose(skeleton);
    pose.local[kHandL].position.x += 0.35f;
    const Quat prop_rotation = global_rotation(pose, skeleton, kProp);
    CHECK(rig.apply(pose, 1.0f / 60.0f));
    const Vec3 prop = bone_position(pose, skeleton, kProp);
    CHECK_NEAR(prop.x, bone_position(pose, skeleton, kHandL).x, 1.0e-4f);
    CHECK_NEAR(prop.y, 1.0f, 1.0e-4f);
    CHECK_NEAR(prop.z, 0.0f, 1.0e-4f);
    CHECK(std::fabs(quat_dot(prop_rotation, global_rotation(pose, skeleton, kProp))) > 0.9999f);

    const Vec3 forward = global_rotation(pose, skeleton, kHead).rotate(Vec3::unit_z());
    CHECK(angle_between(forward, normalize(aim_target - bone_position(pose, skeleton, kHead))) < 2.0e-2f);
}

TEST_CASE(control_rig_op_order_and_determinism) {
    const Skeleton skeleton = make_arm_skeleton();
    RigAsset asset;
    asset.add_parent("hand_l", "prop");
    asset.add_transform("hand_l", "prop", Transform{}, RigAxisFilter::All, RigAxisFilter::All,
                        RigAxisFilter::All);
    CHECK(asset.finalize(skeleton));
    ControlRig rig;
    CHECK(rig.bind(&asset, &skeleton));

    Pose first = bind_pose(skeleton);
    Pose second = bind_pose(skeleton);
    first.local[kHandL].position.x += 0.2f;
    second.local[kHandL].position.x += 0.2f;
    CHECK(rig.apply(first, 1.0f / 60.0f));
    CHECK(rig.apply(second, 1.0f / 60.0f));
    CHECK(matrix_near(rig_global_matrix(first, skeleton, kProp), rig_global_matrix(second, skeleton, kProp),
                      0.0f));

    RigAsset reversed;
    reversed.add_transform("hand_l", "prop", Transform{}, RigAxisFilter::All, RigAxisFilter::All,
                           RigAxisFilter::All);
    reversed.add_parent("hand_l", "prop");
    CHECK(reversed.finalize(skeleton));
    ControlRig reversed_rig;
    CHECK(reversed_rig.bind(&reversed, &skeleton));
    Pose reverse_pose = bind_pose(skeleton);
    reverse_pose.local[kHandL].position.x += 0.2f;
    CHECK(reversed_rig.apply(reverse_pose, 1.0f / 60.0f));
    CHECK(!matrix_near(rig_global_matrix(first, skeleton, kProp),
                       rig_global_matrix(reverse_pose, skeleton, kProp), 1.0e-4f));
}

TEST_CASE(control_rig_retarget_mapping_height_and_time) {
    const Skeleton source = make_humanoid(1.0f, 1.0f);
    const Skeleton target = make_humanoid(1.5f, 1.0f);
    RetargetMap map;
    CHECK(map.build_by_name(source, target));
    CHECK(map.compatible(source, target));
    CHECK(map.mapping_count() == source.bone_count());

    Pose source_pose = bind_pose(source);
    source_pose.local[kRoot].position = Vec3{0.3f, 0.5f, 0.1f};
    source_pose.local[kPelvis].position.y += 0.2f;
    source_pose.local[kThighL].rotation = Quat::from_axis_angle(Vec3::unit_z(), 0.2f);
    source_pose.local[kHead].rotation = Quat::from_axis_angle(Vec3::unit_y(), 0.1f);

    RetargetOptions options;
    options.height_scale = 1.5f;
    Pose target_pose = bind_pose(target);
    CHECK(map.apply(source_pose, source, target_pose, target, options));

    const Vec3 root = target_pose.local[kRoot].position;
    CHECK_NEAR(root.x, 0.3f, 1.0e-5f);
    CHECK_NEAR(root.y, 0.75f, 1.0e-5f);
    CHECK_NEAR(root.z, 0.1f, 1.0e-5f);
    CHECK_NEAR(target_pose.local[kPelvis].position.y, 1.5f + 0.3f, 1.0e-5f);
    CHECK(std::fabs(quat_dot(target_pose.local[kThighL].rotation,
                             source_pose.local[kThighL].rotation)) > 0.9999f);

    CHECK_NEAR(retarget_time(0.5f, 2.0f, false), 1.0f, 1.0e-6f);
    CHECK_NEAR(retarget_time(1.0f, 2.0f, true), 0.0f, 1.0e-6f);
    CHECK_NEAR(retarget_time(2.0f, 2.0f, false), 2.0f, 1.0e-6f);
}

TEST_CASE(control_rig_retarget_foot_contact_and_clip_time) {
    const Skeleton source = make_humanoid(1.0f, 1.0f);
    const Skeleton target = make_humanoid(1.0f, 1.4f);
    RetargetMap map;
    CHECK(map.build_by_name(source, target));
    CHECK(map.add_foot_contact(source, target, "foot_l", "foot_l"));

    RetargetOptions options;
    options.height_scale = 1.0f;
    options.preserve_foot_contact = true;
    const u8 contact[] = {1};
    Pose source_pose = bind_pose(source);
    Pose target_pose = bind_pose(target);
    const f32 target_foot_before = bone_position(target_pose, target, kFootL).y;
    CHECK(target_foot_before < -0.1f);
    CHECK(map.apply(source_pose, source, target_pose, target, options, std::span<const u8>(contact, 1)));
    CHECK_NEAR(bone_position(target_pose, target, kFootL).y,
               bone_position(source_pose, source, kFootL).y, 1.0e-3f);
    CHECK(bone_position(target_pose, target, kRoot).y > 0.1f);

    Clip clip;
    clip.name = "retarget_root";
    clip.duration = 2.0f;
    clip.loop = false;
    clip.root_bone = kRoot;
    Track track;
    track.bone = kRoot;
    track.path = TrackPath::Translation;
    track.interpolation = Interpolation::Linear;
    track.times = {0.0f, 2.0f};
    track.values = {Vec4{0.0f, 0.0f, 0.0f, 0.0f}, Vec4{10.0f, 0.0f, 0.0f, 0.0f}};
    clip.tracks.push_back(track);

    const Skeleton scaled_target = make_humanoid(1.0f, 1.0f);
    RetargetMap clip_map;
    CHECK(clip_map.build_by_name(source, scaled_target));
    RetargetOptions clip_options;
    Pose clip_pose = bind_pose(scaled_target);
    CHECK(retarget_sample_clip(clip, source, 0.5f, scaled_target, clip_map, clip_options, clip_pose));
    CHECK_NEAR(clip_pose.local[kRoot].position.x, 5.0f, 1.0e-4f);
}

TEST_CASE(control_rig_player_pre_rig_pose_and_application) {
    const Skeleton skeleton = make_arm_skeleton();
    std::vector<Clip> clips(1);
    clips[0].duration = 1.0f;
    clips[0].loop = true;

    RigAsset asset;
    const auto arm_names = name_list({"upperarm_l", "lowerarm_l", "hand_l"});
    const u16 arm = asset.add_chain("arm_l", arm_names);
    const Vec3 root = bone_position(bind_pose(skeleton), skeleton, kUpperArmL);
    asset.add_two_bone(arm, root + Vec3{0.2f, 0.05f, 0.15f}, root + Vec3{0.0f, 1.0f, 0.0f});
    CHECK(asset.finalize(skeleton));

    ControlRig rig;
    CHECK(rig.bind(&asset, &skeleton));
    Player player;
    player.bind(&skeleton, &clips);
    player.set_control_rig(&rig);
    player.play(0, 0.0f, true);
    player.update(1.0f / 60.0f);

    const Vec3 target = root + Vec3{0.2f, 0.05f, 0.15f};
    CHECK(distance(bone_position(player.pose(), skeleton, kHandL), target) < 1.5e-3f);
    CHECK(distance(bone_position(player.pre_rig_pose(), skeleton, kHandL), target) > 1.0e-2f);
    CHECK(player.apply_control_rig(1.0f / 60.0f));
}

TEST_CASE(control_rig_apply_is_deterministic_across_runs) {
    const Skeleton skeleton = make_arm_skeleton();
    RigAsset asset;
    const auto arm_names = name_list({"upperarm_l", "lowerarm_l", "hand_l"});
    const auto look_names = name_list({"neck", "head"});
    const u16 arm = asset.add_chain("arm_l", arm_names);
    const u16 look = asset.add_chain("look", look_names);
    const Vec3 root = bone_position(bind_pose(skeleton), skeleton, kUpperArmL);
    asset.add_two_bone(arm, root + Vec3{0.2f, 0.1f, 0.1f}, root + Vec3{0.0f, 1.0f, 0.0f}, 0.3f, true,
                       1.25f);
    asset.add_look_at(look, bone_position(bind_pose(skeleton), skeleton, kHead) + Vec3{0.5f, 0.2f, 0.5f},
                      Vec3{0.0f, 0.0f, 1.0f}, 0.6f, {}, 1.0f);
    asset.add_parent("hand_l", "prop");
    CHECK(asset.finalize(skeleton));

    Mat4 reference[128];
    for (int run = 0; run < 3; ++run) {
        ControlRig rig;
        CHECK(rig.bind(&asset, &skeleton));
        Pose pose = bind_pose(skeleton);
        CHECK(rig.apply(pose, 1.0f / 60.0f));
        if (run == 0) {
            for (usize bone = 0; bone < kBoneCount; ++bone) {
                reference[bone] = rig_global_matrix(pose, skeleton, static_cast<BoneIndex>(bone));
            }
        } else {
            for (usize bone = 0; bone < kBoneCount; ++bone) {
                CHECK(matrix_near(reference[bone], rig_global_matrix(pose, skeleton, static_cast<BoneIndex>(bone)),
                                  0.0f));
            }
        }
    }
}

namespace {

// Same humanoid hierarchy as make_humanoid(), with the left foot mirrored and rotated the
// way a DCC export of a mirrored limb looks: a negative scale axis plus a real rotation.
Skeleton make_mirrored_humanoid() {
    std::vector<BoneDesc> descs(kBoneCount);
    const auto add = [&descs](BoneIndex index, const char* name, BoneIndex parent, const Vec3& position) {
        descs[index].name_hash = hash_name(name);
        descs[index].parent = parent;
        descs[index].bind_local.position = position;
    };
    add(kRoot, "root", kInvalidBone, {0.0f, 0.0f, 0.0f});
    add(kPelvis, "pelvis", kRoot, {0.0f, 1.0f, 0.0f});
    add(kSpine, "spine", kPelvis, {0.0f, 0.2f, 0.0f});
    add(kNeck, "neck", kSpine, {0.0f, 0.5f, 0.0f});
    add(kHead, "head", kNeck, {0.0f, 0.2f, 0.0f});
    add(kClavL, "clavicle_l", kSpine, {0.1f, 0.4f, 0.0f});
    add(kUpperArmL, "upperarm_l", kClavL, {0.2f, 0.0f, 0.0f});
    add(kLowerArmL, "lowerarm_l", kUpperArmL, {0.3f, 0.0f, 0.0f});
    add(kHandL, "hand_l", kLowerArmL, {0.25f, 0.0f, 0.0f});
    add(kClavR, "clavicle_r", kSpine, {-0.1f, 0.4f, 0.0f});
    add(kUpperArmR, "upperarm_r", kClavR, {-0.2f, 0.0f, 0.0f});
    add(kLowerArmR, "lowerarm_r", kUpperArmR, {-0.3f, 0.0f, 0.0f});
    add(kHandR, "hand_r", kLowerArmR, {-0.25f, 0.0f, 0.0f});
    add(kThighL, "thigh_l", kPelvis, {0.1f, -0.1f, 0.0f});
    add(kCalfL, "calf_l", kThighL, {0.0f, -0.45f, 0.0f});
    add(kFootL, "foot_l", kCalfL, {0.0f, -0.45f, 0.0f});
    add(kToeL, "toe_l", kFootL, {0.0f, 0.0f, 0.15f});
    add(kThighR, "thigh_r", kPelvis, {-0.1f, -0.1f, 0.0f});
    add(kCalfR, "calf_r", kThighR, {0.0f, -0.45f, 0.0f});
    add(kFootR, "foot_r", kCalfR, {0.0f, -0.45f, 0.0f});
    add(kToeR, "toe_r", kFootR, {0.0f, 0.0f, 0.15f});
    add(kProp, "prop", kRoot, {1.0f, 1.0f, 0.0f});
    descs[kFootL].bind_local.scale = Vec3{-1.0f, 1.0f, 1.0f};
    descs[kFootL].bind_local.rotation = Quat::from_axis_angle(Vec3::unit_z(), 0.6f);

    Skeleton skeleton;
    CHECK(skeleton.build(descs));
    return skeleton;
}

bool pose_is_finite(const Pose& pose) {
    for (const Transform& local : pose.local) {
        if (!std::isfinite(local.position.x) || !std::isfinite(local.position.y) ||
            !std::isfinite(local.position.z) || !std::isfinite(local.rotation.x) ||
            !std::isfinite(local.rotation.y) || !std::isfinite(local.rotation.z) ||
            !std::isfinite(local.rotation.w) || !std::isfinite(local.scale.x) ||
            !std::isfinite(local.scale.y) || !std::isfinite(local.scale.z)) {
            return false;
        }
    }
    return true;
}

constexpr f32 kNotANumber = std::numeric_limits<f32>::quiet_NaN();

} // namespace

TEST_CASE(control_rig_non_finite_weight_does_not_poison_the_pose) {
    // Gameplay code drives weights from curves and divides, so a NaN weight reaches
    // set_weight() or an asset default. clamp() keeps NaN and the old `weight <= 0` gate is
    // false for NaN, so LookAt/Parent/Transform/Aim ran with a NaN alpha and wrote NaN
    // rotations that no later frame could recover from. Every op type must fail closed.
    const Skeleton skeleton = make_humanoid();
    const Pose rest = bind_pose(skeleton);
    const Vec3 reach = bone_position(rest, skeleton, kHandL) + Vec3{0.0f, 0.1f, 0.0f};

    for (int which = 0; which < 6; ++which) {
        RigAsset asset;
        const u16 arm_chain = asset.add_chain("arm", name_list({"upperarm_l", "lowerarm_l", "hand_l"}));
        const u16 leg_chain = asset.add_chain("leg", name_list({"thigh_l", "calf_l", "foot_l"}));
        u16 op = kInvalidRigChain;
        switch (which) {
        case 0:
            op = asset.add_look_at(arm_chain, reach, Vec3::unit_x(), 0.4f, {}, kNotANumber);
            break;
        case 1:
            op = asset.add_parent("foot_l", "hand_l", RigAxisFilter::All, RigAxisFilter::All,
                                  RigAxisFilter::All, kNotANumber);
            break;
        case 2:
            op = asset.add_transform("foot_l", "hand_l", Transform{}, RigAxisFilter::All,
                                     RigAxisFilter::All, RigAxisFilter::All, kNotANumber);
            break;
        case 3:
            op = asset.add_aim("hand_l", reach, Vec3::unit_x(), 0.4f, 0.0f, kNotANumber);
            break;
        case 4:
            op = asset.add_two_bone(arm_chain, reach, Vec3{0.0f, -1.0f, 0.0f}, 0.0f, false, 1.25f,
                                    kNotANumber);
            break;
        case 5:
            op = asset.add_foot(leg_chain, 0, Vec3{}, Vec3::unit_y(), 1.0f, "pelvis", 0.1f,
                                kNotANumber);
            break;
        }
        REQUIRE(op != kInvalidRigChain);
        REQUIRE(asset.finalize(skeleton));

        ControlRig rig;
        REQUIRE(rig.bind(&asset, &skeleton));
        Pose pose = rest;
        if (which == 5) {
            rig.set_target(op, bone_position(rest, skeleton, kFootL));
        }
        const bool applied = rig.apply(pose, 1.0f / 60.0f);
        CHECK(!applied);
        CHECK(pose_is_finite(pose));
        for (usize bone = 0; bone < kBoneCount; ++bone) {
            CHECK(matrix_near(rig_global_matrix(pose, skeleton, static_cast<BoneIndex>(bone)),
                              rig_global_matrix(rest, skeleton, static_cast<BoneIndex>(bone)), 1.0e-6f));
        }
    }

    // The same through the runtime setter. A later finite write must bring the op back:
    // a NaN must not latch the op off forever.
    {
        RigAsset asset;
        const u16 arm_chain = asset.add_chain("arm", name_list({"upperarm_l", "lowerarm_l", "hand_l"}));
        const u16 op = asset.add_look_at(arm_chain, reach, Vec3::unit_x(), 0.4f, {});
        REQUIRE(asset.finalize(skeleton));
        ControlRig rig;
        REQUIRE(rig.bind(&asset, &skeleton));
        rig.set_weight(op, kNotANumber);
        CHECK(rig.weight(op) == 0.0f);
        Pose pose = rest;
        CHECK(!rig.apply(pose, 1.0f / 60.0f));
        CHECK(pose_is_finite(pose));

        rig.set_weight(op, 1.0f);
        Pose live = rest;
        CHECK(rig.apply(live, 1.0f / 60.0f));
        CHECK(pose_is_finite(live));
    }
}

TEST_CASE(control_rig_parent_constraint_preserves_a_mirrored_bind_pose) {
    // A mirrored limb (negative bind scale, as mirrored DCC exports produce) has a global
    // matrix with negative determinant. decompose_matrix() reported the absolute column
    // lengths as scale, which folded the mirror into the "rotation": quat_from_matrix() got
    // a reflection and returned an arbitrary rotation, so a Parent/Transform constraint on
    // such a bone flipped scale.x from -1 to +1 and rotated the bone by an unrelated amount.
    // At bind pose the constraint has to be an exact no-op.
    const Skeleton skeleton = make_mirrored_humanoid();
    const Pose rest = bind_pose(skeleton);
    REQUIRE(rest.local[kFootL].scale.x < 0.0f);
    // The mirrored bone's global basis is left-handed, which is exactly what broke the
    // rotation extraction.
    const Mat4 foot_global = rig_global_matrix(rest, skeleton, kFootL);
    const f32 mirrored_determinant =
        foot_global.m[0] * (foot_global.m[5] * foot_global.m[10] - foot_global.m[6] * foot_global.m[9]) -
        foot_global.m[4] * (foot_global.m[1] * foot_global.m[10] - foot_global.m[2] * foot_global.m[9]) +
        foot_global.m[8] * (foot_global.m[1] * foot_global.m[6] - foot_global.m[2] * foot_global.m[5]);
    REQUIRE(mirrored_determinant < 0.0f);

    RigAsset asset;
    REQUIRE(asset.add_parent("hand_l", "foot_l") != kInvalidRigChain);
    REQUIRE(asset.finalize(skeleton));
    ControlRig rig;
    REQUIRE(rig.bind(&asset, &skeleton));
    Pose pose = rest;
    CHECK(rig.apply(pose, 1.0f / 60.0f));
    CHECK(pose_is_finite(pose));
    for (usize bone = 0; bone < kBoneCount; ++bone) {
        CHECK(matrix_near(rig_global_matrix(pose, skeleton, static_cast<BoneIndex>(bone)),
                          rig_global_matrix(rest, skeleton, static_cast<BoneIndex>(bone)), 1.0e-6f));
    }
    CHECK(pose.local[kFootL].scale.x == -1.0f);
    CHECK(pose.local[kFootL].scale.y == 1.0f);
    CHECK(pose.local[kFootL].rotation.z == rest.local[kFootL].rotation.z);

    // A Transform constraint copying a mirrored source keeps the mirror as well.
    RigAsset copy_asset;
    REQUIRE(copy_asset.add_transform("foot_l", "prop", Transform{}, RigAxisFilter::All,
                                     RigAxisFilter::All, RigAxisFilter::All) != kInvalidRigChain);
    REQUIRE(copy_asset.finalize(skeleton));
    ControlRig copy_rig;
    REQUIRE(copy_rig.bind(&copy_asset, &skeleton));
    Pose copied = rest;
    CHECK(copy_rig.apply(copied, 1.0f / 60.0f));
    CHECK(pose_is_finite(copied));
    CHECK(copied.local[kProp].scale.x == -1.0f);
    CHECK(matrix_near(rig_global_matrix(copied, skeleton, kProp),
                      rig_global_matrix(rest, skeleton, kFootL), 1.0e-5f));
}

TEST_CASE(control_rig_two_bone_near_reach_stretch_keeps_a_reasonable_scale) {
    // A uniform scale s moves the natural reach band to [s * |l1 - l2|, s * (l1 + l2)], so a
    // target inside the folded band needs s = distance / |l1 - l2|. The solver divided by
    // (l1 + l2) instead, which still lands the effector on the target - both segments shrink
    // by the same s - but over-shrinks by (l1 + l2) / |l1 - l2|: a 0.3 / 0.25 arm asked for a
    // point 0.02 from its root scaled itself to 3.6% of its length where 40% is enough, and
    // the limb collapsed to nothing. |l1 - l2| here is 0.05.
    const Skeleton skeleton = make_humanoid();
    const Pose rest = bind_pose(skeleton);
    const Vec3 root = bone_position(rest, skeleton, kUpperArmL);

    for (const f32 reach : {0.02f, 0.03f, 0.04f}) {
        Pose pose = rest;
        TwoBoneIkSettings settings;
        settings.target = root + Vec3{0.0f, -reach, 0.0f};
        settings.pole = root + Vec3{1.0f, 0.0f, 0.0f};
        settings.allow_stretch = true;
        settings.stretch_min = 0.0f;
        settings.stretch_max = 1.25f;

        REQUIRE(solve_two_bone(pose, skeleton, kUpperArmL, kLowerArmL, kHandL, settings));
        CHECK(distance(bone_position(pose, skeleton, kHandL), settings.target) < 5.0e-4f);
        CHECK_NEAR(pose.local[kUpperArmL].scale.x, reach / 0.05f, 2.0e-3f);
        CHECK_NEAR(pose.local[kUpperArmL].scale.y, reach / 0.05f, 2.0e-3f);
        CHECK_NEAR(pose.local[kUpperArmL].scale.z, reach / 0.05f, 2.0e-3f);
    }

    // stretch_min still floors the compression, so an unreachable fold only compresses so far.
    Pose floored = rest;
    TwoBoneIkSettings settings;
    settings.target = root + Vec3{0.0f, -0.005f, 0.0f};
    settings.pole = root + Vec3{1.0f, 0.0f, 0.0f};
    settings.allow_stretch = true;
    settings.stretch_min = 0.5f;
    REQUIRE(solve_two_bone(floored, skeleton, kUpperArmL, kLowerArmL, kHandL, settings));
    CHECK_NEAR(floored.local[kUpperArmL].scale.x, 0.5f, 1.0e-5f);
}
