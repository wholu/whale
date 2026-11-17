#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <vector>

#include "whale/animation/ControlRig.h"
#include "whale/animation/Ik.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Retarget.h"
#include "whale/animation/Skeleton.h"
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
    kBoneCount,
};

enum ChainBone : BoneIndex {
    kChainRoot = 0,
    kChain1,
    kChain2,
    kChain3,
    kChain4,
    kChainBranch,
    kChainCount,
};

Skeleton make_humanoid(f32 scale = 1.0f, f32 leg_scale = 1.0f, f32 forearm_scale = 1.0f) {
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
    add(kLowerArmL, "lowerarm_l", kUpperArmL, {0.3f * forearm_scale, 0.0f, 0.0f});
    add(kHandL, "hand_l", kLowerArmL, {0.25f, 0.0f, 0.0f});
    add(kClavR, "clavicle_r", kSpine, {-0.1f, 0.4f, 0.0f});
    add(kUpperArmR, "upperarm_r", kClavR, {-0.2f, 0.0f, 0.0f});
    add(kLowerArmR, "lowerarm_r", kUpperArmR, {-0.3f * forearm_scale, 0.0f, 0.0f});
    add(kHandR, "hand_r", kLowerArmR, {-0.25f, 0.0f, 0.0f});
    add(kThighL, "thigh_l", kPelvis, {0.1f, -0.1f * leg_scale, 0.0f});
    add(kCalfL, "calf_l", kThighL, {0.0f, -0.45f * leg_scale, 0.0f});
    add(kFootL, "foot_l", kCalfL, {0.0f, -0.45f * leg_scale, 0.0f});
    add(kToeL, "toe_l", kFootL, {0.0f, 0.0f, 0.15f});
    add(kThighR, "thigh_r", kPelvis, {-0.1f, -0.1f * leg_scale, 0.0f});
    add(kCalfR, "calf_r", kThighR, {0.0f, -0.45f * leg_scale, 0.0f});
    add(kFootR, "foot_r", kCalfR, {0.0f, -0.45f * leg_scale, 0.0f});
    add(kToeR, "toe_r", kFootR, {0.0f, 0.0f, 0.15f});

    Skeleton skeleton;
    CHECK(skeleton.build(descs));
    return skeleton;
}

Skeleton make_chain_skeleton() {
    std::vector<BoneDesc> descs(kChainCount);
    descs[kChainRoot].name_hash = hash_name("chain_root");
    descs[kChain1].name_hash = hash_name("chain_1");
    descs[kChain1].parent = kChainRoot;
    descs[kChain1].bind_local.position = {0.0f, 0.4f, 0.0f};
    descs[kChain2].name_hash = hash_name("chain_2");
    descs[kChain2].parent = kChain1;
    descs[kChain2].bind_local.position = {0.0f, 0.4f, 0.0f};
    descs[kChain3].name_hash = hash_name("chain_3");
    descs[kChain3].parent = kChain2;
    descs[kChain3].bind_local.position = {0.0f, 0.4f, 0.0f};
    descs[kChain4].name_hash = hash_name("chain_4");
    descs[kChain4].parent = kChain3;
    descs[kChain4].bind_local.position = {0.0f, 0.4f, 0.0f};
    descs[kChainBranch].name_hash = hash_name("chain_branch");
    descs[kChainBranch].parent = kChain2;
    descs[kChainBranch].bind_local.position = {0.2f, 0.0f, 0.0f};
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

void check_chain_lengths(const Pose& pose, const Skeleton& skeleton, const std::vector<BoneIndex>& bones,
                         f32 expected) {
    for (usize index = 0; index + 1 < bones.size(); ++index) {
        CHECK_NEAR(distance(position(pose, skeleton, bones[index]),
                            position(pose, skeleton, bones[index + 1])),
                   expected, 1.0e-4f);
    }
}

[[nodiscard]] u32 float_bits(f32 value) {
    return std::bit_cast<u32>(value);
}

[[nodiscard]] bool vec3_bits_equal(const Vec3& a, const Vec3& b) {
    return float_bits(a.x) == float_bits(b.x) && float_bits(a.y) == float_bits(b.y) &&
           float_bits(a.z) == float_bits(b.z);
}

[[nodiscard]] bool quat_bits_equal(const Quat& a, const Quat& b) {
    return float_bits(a.x) == float_bits(b.x) && float_bits(a.y) == float_bits(b.y) &&
           float_bits(a.z) == float_bits(b.z) && float_bits(a.w) == float_bits(b.w);
}

[[nodiscard]] bool transform_bits_equal(const Transform& a, const Transform& b) {
    return vec3_bits_equal(a.position, b.position) && quat_bits_equal(a.rotation, b.rotation) &&
           vec3_bits_equal(a.scale, b.scale);
}

[[nodiscard]] bool pose_bits_equal(const Pose& a, const Pose& b) {
    if (a.local.size() != b.local.size() || a.active != b.active) {
        return false;
    }
    for (usize index = 0; index < a.local.size(); ++index) {
        if (!transform_bits_equal(a.local[index], b.local[index])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] RetargetLodStats zero_stats() {
    return {};
}

[[nodiscard]] bool stats_equal(const RetargetLodStats& a, const RetargetLodStats& b) {
    return a.skipped_entries == b.skipped_entries && a.skipped_roots == b.skipped_roots &&
           a.skipped_chains == b.skipped_chains && a.contacts_used == b.contacts_used;
}

} // namespace

TEST_CASE(fullbody_ik_build_chain_validates_hierarchy) {
    const Skeleton skeleton = make_chain_skeleton();
    std::array<BoneIndex, kIkMaxChainBones> chain{};
    u8 count = 0;
    CHECK(build_ik_chain(skeleton, kChainRoot, kChain4, std::span<BoneIndex>(chain), count));
    REQUIRE(count == 5);
    CHECK(chain[0] == kChainRoot);
    CHECK(chain[1] == kChain1);
    CHECK(chain[4] == kChain4);

    CHECK(!build_ik_chain(skeleton, kChain4, kChainBranch, std::span<BoneIndex>(chain), count));
    CHECK(!build_ik_chain(skeleton, kChain2, kChain2, std::span<BoneIndex>(chain), count));
    CHECK(!build_ik_chain(skeleton, kChainRoot, static_cast<BoneIndex>(kChainCount),
                          std::span<BoneIndex>(chain), count));

    std::array<BoneIndex, 2> too_small{};
    CHECK(!build_ik_chain(skeleton, kChainRoot, kChain4, std::span<BoneIndex>(too_small), count));
}

TEST_CASE(fullbody_ik_fabrik_reaches_target_and_keeps_lengths) {
    const Skeleton skeleton = make_chain_skeleton();
    Pose pose = bind_pose(skeleton);
    ChainIkSettings settings;
    settings.target = {0.9f, 0.9f, 0.0f};
    settings.max_iterations = 24;
    REQUIRE(solve_fabrik(pose, skeleton, kChainRoot, kChain4, settings));

    CHECK(distance(position(pose, skeleton, kChain4), settings.target) < 2.0e-3f);
    check_chain_lengths(pose, skeleton, {kChainRoot, kChain1, kChain2, kChain3, kChain4}, 0.4f);
    CHECK_NEAR(position(pose, skeleton, kChainRoot).y, 0.0f, 1.0e-6f);
}

TEST_CASE(fullbody_ik_fabrik_clamps_unreachable_target) {
    const Skeleton skeleton = make_chain_skeleton();
    Pose pose = bind_pose(skeleton);
    ChainIkSettings settings;
    settings.target = {10.0f, 0.0f, 0.0f};
    REQUIRE(solve_fabrik(pose, skeleton, kChainRoot, kChain4, settings));

    const Vec3 end = position(pose, skeleton, kChain4);
    CHECK_NEAR(length(end), 1.6f, 1.0e-3f);
    check_chain_lengths(pose, skeleton, {kChainRoot, kChain1, kChain2, kChain3, kChain4}, 0.4f);
}

TEST_CASE(fullbody_ik_ccd_reaches_target) {
    const Skeleton skeleton = make_chain_skeleton();
    Pose pose = bind_pose(skeleton);
    ChainIkSettings settings;
    settings.target = {0.8f, 1.0f, 0.1f};
    settings.max_iterations = 64;
    settings.ccd_max_angle = 0.4f;
    REQUIRE(solve_ccd(pose, skeleton, kChainRoot, kChain4, settings));

    CHECK(distance(position(pose, skeleton, kChain4), settings.target) < 5.0e-3f);
    check_chain_lengths(pose, skeleton, {kChainRoot, kChain1, kChain2, kChain3, kChain4}, 0.4f);

    Pose dispatched = bind_pose(skeleton);
    REQUIRE(solve_chain_ik(dispatched, skeleton, kChainRoot, kChain4, IkChainSolver::Ccd, settings));
    CHECK(distance(position(dispatched, skeleton, kChain4), settings.target) < 5.0e-3f);
}

TEST_CASE(fullbody_ik_rejects_nonfinite_targets) {
    const Skeleton skeleton = make_chain_skeleton();
    Pose fabrik_pose = bind_pose(skeleton);
    Pose ccd_pose = bind_pose(skeleton);
    ChainIkSettings settings;
    settings.max_iterations = 8;
    settings.target = Vec3{std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f};
    CHECK(!solve_fabrik(fabrik_pose, skeleton, kChainRoot, kChain4, settings));
    CHECK(!solve_ccd(ccd_pose, skeleton, kChainRoot, kChain4, settings));

    settings.target = Vec3{std::numeric_limits<f32>::infinity(), 0.0f, 0.0f};
    CHECK(!solve_fabrik(fabrik_pose, skeleton, kChainRoot, kChain4, settings));
    CHECK(!solve_ccd(ccd_pose, skeleton, kChainRoot, kChain4, settings));

    settings.target = Vec3{0.4f, 0.4f, 0.0f};
    CHECK(solve_fabrik(fabrik_pose, skeleton, kChainRoot, kChain4, settings));
    CHECK(solve_ccd(ccd_pose, skeleton, kChainRoot, kChain4, settings));
}

TEST_CASE(fullbody_ik_chain_alpha_is_exact_noop_at_zero) {
    const Skeleton skeleton = make_chain_skeleton();
    const Pose reference = bind_pose(skeleton);

    ChainIkSettings settings;
    settings.target = {0.2f, 1.1f, 0.5f};
    settings.alpha = 0.0f;

    Pose fabrik_pose = bind_pose(skeleton);
    REQUIRE(solve_fabrik(fabrik_pose, skeleton, kChainRoot, kChain4, settings));
    for (BoneIndex bone = 0; bone < kChainCount; ++bone) {
        CHECK(matrix_near(rig_global_matrix(fabrik_pose, skeleton, bone),
                          rig_global_matrix(reference, skeleton, bone), 0.0f));
    }

    Pose ccd_pose = bind_pose(skeleton);
    REQUIRE(solve_ccd(ccd_pose, skeleton, kChainRoot, kChain4, settings));
    for (BoneIndex bone = 0; bone < kChainCount; ++bone) {
        CHECK(matrix_near(rig_global_matrix(ccd_pose, skeleton, bone),
                          rig_global_matrix(reference, skeleton, bone), 0.0f));
    }
}

TEST_CASE(fullbody_ik_chain_alpha_blends_toward_target) {
    const Skeleton skeleton = make_chain_skeleton();
    const Vec3 target{0.6f, 0.9f, 0.0f};
    const f32 bind_distance = distance(position(bind_pose(skeleton), skeleton, kChain4), target);

    ChainIkSettings half;
    half.target = target;
    half.alpha = 0.5f;
    Pose half_pose = bind_pose(skeleton);
    REQUIRE(solve_fabrik(half_pose, skeleton, kChainRoot, kChain4, half));
    const f32 half_distance = distance(position(half_pose, skeleton, kChain4), target);

    ChainIkSettings full = half;
    full.alpha = 1.0f;
    Pose full_pose = bind_pose(skeleton);
    REQUIRE(solve_fabrik(full_pose, skeleton, kChainRoot, kChain4, full));
    const f32 full_distance = distance(position(full_pose, skeleton, kChain4), target);

    CHECK(half_distance < bind_distance);
    CHECK(half_distance > full_distance);
    CHECK(full_distance < 2.0e-3f);
}

TEST_CASE(fullbody_ik_hand_target_and_orientation) {
    const Skeleton skeleton = make_humanoid();
    Pose pose = bind_pose(skeleton);
    const Vec3 shoulder = position(pose, skeleton, kUpperArmL);
    const Vec3 target = shoulder + Vec3{0.25f, 0.15f, 0.15f};
    const Quat target_rotation = Quat::from_axis_angle(Vec3::unit_z(), 0.4f);

    HandIkSettings settings;
    settings.target = target;
    settings.has_rotation = true;
    settings.rotation = target_rotation;
    settings.alpha = 1.0f;
    REQUIRE(solve_hand_ik(pose, skeleton, kUpperArmL, kLowerArmL, kHandL, settings));

    CHECK(distance(position(pose, skeleton, kHandL), target) < 2.0e-3f);
    CHECK(std::fabs(quat_dot(rotation(pose, skeleton, kHandL), target_rotation)) > 0.999f);
}

TEST_CASE(fullbody_ik_spine_chain_reaches_chest_target) {
    const Skeleton skeleton = make_humanoid();
    FullBodyIk full_body;
    REQUIRE(full_body.bind(skeleton));
    CHECK(full_body.has_spine_chain());

    Pose pose = bind_pose(skeleton);
    const Vec3 hips = position(pose, skeleton, kPelvis);
    FullBodyIkTargets targets;
    targets.has_chest = true;
    targets.chest = hips + Vec3{0.3f, 0.55f, 0.0f};
    FullBodyIkSettings settings;
    settings.iterations = 24;
    REQUIRE(full_body.apply(pose, targets, settings));

    CHECK(distance(position(pose, skeleton, kNeck), targets.chest) < 2.0e-3f);
    CHECK(distance(position(pose, skeleton, kPelvis), hips) < 1.0e-6f);
}

TEST_CASE(fullbody_ik_foot_planting_under_pelvis_motion) {
    const Skeleton skeleton = make_humanoid();
    FullBodyIk full_body;
    REQUIRE(full_body.bind(skeleton));
    CHECK(full_body.has_left_leg());
    CHECK(full_body.has_right_leg());
    CHECK(full_body.has_left_arm());

    Pose pose = bind_pose(skeleton);
    const Vec3 left_foot = position(pose, skeleton, kFootL);
    const Vec3 right_foot = position(pose, skeleton, kFootR);
    const Vec3 pelvis = position(pose, skeleton, kPelvis);

    FullBodyIkTargets targets;
    targets.has_pelvis = true;
    targets.pelvis = pelvis + Vec3{0.0f, -0.12f, 0.0f};
    targets.has_left_foot = true;
    targets.left_foot = left_foot;
    targets.has_right_foot = true;
    targets.right_foot = right_foot;

    FullBodyIkSettings settings;
    settings.iterations = 12;
    REQUIRE(full_body.apply(pose, targets, settings));

    CHECK(distance(position(pose, skeleton, kFootL), left_foot) < 3.0e-3f);
    CHECK(distance(position(pose, skeleton, kFootR), right_foot) < 3.0e-3f);
    CHECK(position(pose, skeleton, kPelvis).y < pelvis.y - 0.1f);
}

TEST_CASE(fullbody_ik_arms_and_legs_full_body_pass) {
    const Skeleton skeleton = make_humanoid();
    FullBodyIk full_body;
    REQUIRE(full_body.bind(skeleton));

    Pose pose = bind_pose(skeleton);
    const Vec3 left_foot = position(pose, skeleton, kFootL);
    const Vec3 right_foot = position(pose, skeleton, kFootR);
    const Vec3 left_shoulder = position(pose, skeleton, kUpperArmL);
    const Vec3 right_shoulder = position(pose, skeleton, kUpperArmR);

    FullBodyIkTargets targets;
    targets.has_left_foot = true;
    targets.left_foot = left_foot + Vec3{0.0f, 0.08f, 0.05f};
    targets.has_right_foot = true;
    targets.right_foot = right_foot;
    targets.has_left_hand = true;
    targets.left_hand = left_shoulder + Vec3{0.2f, 0.2f, 0.1f};
    targets.has_right_hand = true;
    targets.right_hand = right_shoulder + Vec3{-0.2f, 0.1f, 0.15f};

    FullBodyIkSettings settings;
    settings.iterations = 16;
    REQUIRE(full_body.apply(pose, targets, settings));

    CHECK(distance(position(pose, skeleton, kFootL), targets.left_foot) < 3.0e-3f);
    CHECK(distance(position(pose, skeleton, kFootR), targets.right_foot) < 3.0e-3f);
    CHECK(distance(position(pose, skeleton, kHandL), targets.left_hand) < 3.0e-3f);
    CHECK(distance(position(pose, skeleton, kHandR), targets.right_hand) < 3.0e-3f);
}

TEST_CASE(fullbody_ik_is_deterministic_across_runs) {
    const Skeleton skeleton = make_humanoid();
    FullBodyIk full_body;
    REQUIRE(full_body.bind(skeleton));

    FullBodyIkTargets targets;
    targets.has_pelvis = true;
    targets.pelvis = {0.05f, 0.92f, 0.02f};
    targets.has_chest = true;
    targets.chest = {0.15f, 1.5f, 0.1f};
    targets.has_left_hand = true;
    targets.left_hand = {0.55f, 1.7f, 0.3f};
    targets.has_right_hand = true;
    targets.right_hand = {-0.5f, 1.65f, 0.2f};
    targets.has_left_foot = true;
    targets.left_foot = {0.1f, 0.02f, 0.05f};
    targets.has_right_foot = true;
    targets.right_foot = {-0.1f, 0.0f, -0.03f};

    FullBodyIkSettings settings;
    settings.iterations = 16;

    Mat4 reference[kMaxBones];
    for (int run = 0; run < 3; ++run) {
        Pose pose = bind_pose(skeleton);
        REQUIRE(full_body.apply(pose, targets, settings));
        if (run == 0) {
            for (usize bone = 0; bone < skeleton.bone_count(); ++bone) {
                reference[bone] = rig_global_matrix(pose, skeleton, static_cast<BoneIndex>(bone));
            }
        } else {
            for (usize bone = 0; bone < skeleton.bone_count(); ++bone) {
                CHECK(matrix_near(reference[bone],
                                  rig_global_matrix(pose, skeleton, static_cast<BoneIndex>(bone)),
                                  0.0f));
            }
        }
    }
}

TEST_CASE(fullbody_ik_retarget_arm_and_leg_chains) {
    const Skeleton source = make_humanoid(1.0f, 1.0f);
    const Skeleton target = make_humanoid(1.5f, 1.0f);

    IkRetargetChainPair arm;
    arm.source_start = hash_name("upperarm_l");
    arm.source_end = hash_name("hand_l");
    arm.target_start = arm.source_start;
    arm.target_end = arm.source_end;
    IkRetargetChainPair leg;
    leg.source_start = hash_name("thigh_l");
    leg.source_end = hash_name("foot_l");
    leg.target_start = leg.source_start;
    leg.target_end = leg.source_end;
    const std::vector<IkRetargetChainPair> chains = {arm, leg};

    IkRetargeter retargeter;
    REQUIRE(retargeter.build_by_name(source, target, chains));
    CHECK(retargeter.chain_count() == 2);
    CHECK(retargeter.compatible(source, target));

    Pose source_pose = bind_pose(source);
    source_pose.local[kLowerArmL].rotation = Quat::from_axis_angle(Vec3::unit_z(), radians(60.0f));
    source_pose.local[kThighL].rotation = Quat::from_axis_angle(Vec3::unit_x(), radians(35.0f));
    const Vec3 source_arm_start = position(source_pose, source, kUpperArmL);
    const Vec3 source_arm_end = position(source_pose, source, kHandL);
    const Vec3 source_leg_start = position(source_pose, source, kThighL);
    const Vec3 source_leg_end = position(source_pose, source, kFootL);

    RetargetOptions options;
    options.height_scale = 1.5f;
    Pose target_pose = bind_pose(target);
    REQUIRE(retargeter.apply(source_pose, source, target_pose, target, options));

    const Vec3 target_arm_start = position(target_pose, target, kUpperArmL);
    const Vec3 target_arm_end = position(target_pose, target, kHandL);
    const Vec3 target_leg_start = position(target_pose, target, kThighL);
    const Vec3 target_leg_end = position(target_pose, target, kFootL);

    const f32 source_arm_length = distance(source_arm_start, source_arm_end);
    const f32 source_leg_length = distance(source_leg_start, source_leg_end);
    const f32 source_bind_arm = distance(position(bind_pose(source), source, kUpperArmL),
                                         position(bind_pose(source), source, kHandL));
    const f32 source_bind_leg = distance(position(bind_pose(source), source, kThighL),
                                         position(bind_pose(source), source, kFootL));
    const f32 target_bind_arm = distance(position(bind_pose(target), target, kUpperArmL),
                                         position(bind_pose(target), target, kHandL));
    const f32 target_bind_leg = distance(position(bind_pose(target), target, kThighL),
                                         position(bind_pose(target), target, kFootL));

    CHECK_NEAR(distance(target_arm_start, target_arm_end),
               target_bind_arm * (source_arm_length / source_bind_arm), 5.0e-3f);
    CHECK_NEAR(distance(target_leg_start, target_leg_end),
               target_bind_leg * (source_leg_length / source_bind_leg), 5.0e-3f);

    const Vec3 source_arm_dir = normalize(source_arm_end - source_arm_start);
    const Vec3 target_arm_dir = normalize(target_arm_end - target_arm_start);
    CHECK(dot(source_arm_dir, target_arm_dir) > 0.999f);
    const Vec3 source_leg_dir = normalize(source_leg_end - source_leg_start);
    const Vec3 target_leg_dir = normalize(target_leg_end - target_leg_start);
    CHECK(dot(source_leg_dir, target_leg_dir) > 0.999f);

    // The retargeted pose is independent of evaluation order and previous runs.
    Pose repeat = bind_pose(target);
    REQUIRE(retargeter.apply(source_pose, source, repeat, target, options));
    for (usize bone = 0; bone < target.bone_count(); ++bone) {
        CHECK(matrix_near(rig_global_matrix(target_pose, target, static_cast<BoneIndex>(bone)),
                          rig_global_matrix(repeat, target, static_cast<BoneIndex>(bone)), 0.0f));
    }
}

TEST_CASE(fullbody_ik_retarget_end_rotation_and_ik_toggle) {
    const Skeleton source = make_humanoid(1.0f, 1.0f);
    // Non-uniform arm proportions make the FK base pose differ from the IK goal.
    const Skeleton target = make_humanoid(1.2f, 1.0f, 1.6f);

    IkRetargetChainPair arm;
    arm.source_start = hash_name("upperarm_l");
    arm.source_end = hash_name("hand_l");
    arm.target_start = arm.source_start;
    arm.target_end = arm.source_end;
    const std::vector<IkRetargetChainPair> chains = {arm};

    IkRetargeter retargeter;
    REQUIRE(retargeter.build_by_name(source, target, chains));

    Pose source_pose = bind_pose(source);
    source_pose.local[kLowerArmL].rotation = Quat::from_axis_angle(Vec3::unit_z(), radians(50.0f));
    source_pose.local[kHandL].rotation = Quat::from_axis_angle(Vec3::unit_z(), 0.5f);
    const Quat source_hand_rotation = rotation(source_pose, source, kHandL);
    const Quat source_bind_hand = rotation(bind_pose(source), source, kHandL);
    const Quat target_bind_hand = rotation(bind_pose(target), target, kHandL);
    const Quat expected =
        ((source_hand_rotation * source_bind_hand.conjugate()).normalized() * target_bind_hand)
            .normalized();

    RetargetOptions options;
    options.height_scale = 1.2f;
    Pose target_pose = bind_pose(target);
    REQUIRE(retargeter.apply(source_pose, source, target_pose, target, options));
    CHECK(std::fabs(quat_dot(rotation(target_pose, target, kHandL), expected)) > 0.999f);

    IkRetargetOptions no_ik;
    no_ik.enable_ik = false;
    Pose fk_pose = bind_pose(target);
    REQUIRE(retargeter.apply(source_pose, source, fk_pose, target, options, no_ik));
    CHECK(!matrix_near(rig_global_matrix(target_pose, target, kHandL),
                       rig_global_matrix(fk_pose, target, kHandL), 1.0e-3f));
}

TEST_CASE(fullbody_ik_retarget_foot_contact_stays_proportional) {
    const Skeleton source = make_humanoid(1.0f, 1.0f);
    const Skeleton target = make_humanoid(1.0f, 1.4f);

    IkRetargetChainPair left_leg;
    left_leg.source_start = hash_name("thigh_l");
    left_leg.source_end = hash_name("foot_l");
    left_leg.target_start = left_leg.source_start;
    left_leg.target_end = left_leg.source_end;
    IkRetargetChainPair right_leg = left_leg;
    right_leg.source_start = hash_name("thigh_r");
    right_leg.source_end = hash_name("foot_r");
    right_leg.target_start = right_leg.source_start;
    right_leg.target_end = right_leg.source_end;
    const std::vector<IkRetargetChainPair> chains = {left_leg, right_leg};

    IkRetargeter retargeter;
    REQUIRE(retargeter.build_by_name(source, target, chains));

    // The source raises one foot; the target must raise its own foot by the
    // same fraction of its (longer) leg, not by the source's absolute height.
    Pose source_pose = bind_pose(source);
    const Vec3 source_hip = position(source_pose, source, kThighL);
    const Vec3 source_foot = position(source_pose, source, kFootL);
    const Vec3 source_lift = source_foot + Vec3{0.0f, 0.2f, 0.0f};
    TwoBoneIkSettings lift;
    lift.target = source_lift;
    lift.alpha = 1.0f;
    REQUIRE(solve_two_bone(source_pose, source, kThighL, kCalfL, kFootL, lift));

    RetargetOptions options;
    options.height_scale = 1.0f;
    Pose target_pose = bind_pose(target);
    REQUIRE(retargeter.apply(source_pose, source, target_pose, target, options));

    const Vec3 target_hip = position(target_pose, target, kThighL);
    const f32 source_ratio = distance(source_hip, source_lift) /
                             distance(source_hip, source_foot);
    const f32 target_distance = distance(target_hip, position(target_pose, target, kFootL));
    const f32 target_bind = distance(position(bind_pose(target), target, kThighL),
                                     position(bind_pose(target), target, kFootL));
    CHECK_NEAR(target_distance, target_bind * source_ratio, 8.0e-3f);
}

// the pose driver
// crashed when the current LOD stripped a source bone. These cases cover the
// opt-in Whale guard; its LOD cut is Pose::active / Skeleton::active_bones().

TEST_CASE(fullbody_ik_retarget_lod_full_lod_parity) {
    Skeleton source = make_humanoid();
    Skeleton target = make_humanoid(1.2f);
    source.set_active_bones(kBoneCount);
    target.set_active_bones(kBoneCount);
    RetargetMap map;
    REQUIRE(map.build_by_name(source, target));

    Pose source_pose = bind_pose(source);
    source_pose.local[kRoot].position.y += 0.13f;
    source_pose.local[kPelvis].position.y += 0.05f;
    source_pose.local[kHead].rotation = Quat::from_axis_angle(Vec3::unit_z(), radians(45.0f));
    source_pose.local[kLowerArmL].rotation = Quat::from_axis_angle(Vec3::unit_x(), radians(30.0f));

    RetargetOptions off;
    off.respect_source_lod = false;
    RetargetOptions on = off;
    on.respect_source_lod = true;

    Pose expected = bind_pose(target);
    REQUIRE(map.apply(source_pose, source, expected, target, off));
    Pose guarded = bind_pose(target);
    REQUIRE(map.apply(source_pose, source, guarded, target, on));
    CHECK(pose_bits_equal(expected, guarded));
    CHECK(stats_equal(map.lod_stats(), zero_stats()));
}

TEST_CASE(fullbody_ik_retarget_lod_strips_mapped_bone) {
    Skeleton source = make_humanoid();
    const Skeleton target = make_humanoid(1.1f);
    source.set_active_bones(kHead); // prefix 0..3; kHead and later are stripped
    // A single explicit pair keeps the skipped-entry count unambiguous.
    const std::array<RetargetBonePair, 1> pairs{{
        {hash_name("head"), hash_name("head"), 1.0f},
    }};
    RetargetMap map;
    REQUIRE(map.build(source, target, pairs));

    Pose source_pose = bind_pose(source);
    source_pose.local[kHead].rotation = Quat::from_axis_angle(Vec3::unit_z(), radians(90.0f));

    RetargetOptions off;
    RetargetOptions on = off;
    on.respect_source_lod = true;

    const Quat bind_head = target.bones[kHead].bind_local.rotation;
    Pose stale = bind_pose(target);
    REQUIRE(map.apply(source_pose, source, stale, target, off));
    CHECK(std::fabs(quat_dot(stale.local[kHead].rotation, bind_head)) < 0.999f);

    Pose guarded = bind_pose(target);
    REQUIRE(map.apply(source_pose, source, guarded, target, on));
    CHECK(quat_bits_equal(guarded.local[kHead].rotation, bind_head));
    CHECK(map.lod_stats().skipped_entries == 1);
    CHECK(map.lod_stats().skipped_roots == 0);
    CHECK(map.lod_stats().contacts_used == 0);
}

TEST_CASE(fullbody_ik_retarget_lod_strips_root_and_hips) {
    Skeleton source = make_humanoid();
    const Skeleton target = make_humanoid(1.1f);
    // Empty active prefix: root and pelvis are still valid skeleton bones but
    // have no compact-pose slot (an LOD cut below both translation sources).
    source.set_active_bones(0);
    RetargetMap map;
    REQUIRE(map.build_by_name(source, target));

    Pose source_pose = bind_pose(source);
    source_pose.local[kRoot].position = {0.3f, 0.4f, -0.2f};
    source_pose.local[kPelvis].position = {0.0f, 0.5f, 0.0f};

    RetargetOptions options;
    options.respect_source_lod = true;
    Pose guarded = bind_pose(target);
    REQUIRE(map.apply(source_pose, source, guarded, target, options));

    CHECK(map.lod_stats().skipped_roots == 2);
    CHECK(vec3_bits_equal(guarded.local[kRoot].position, target.bones[kRoot].bind_local.position));
    CHECK(vec3_bits_equal(guarded.local[kPelvis].position, target.bones[kPelvis].bind_local.position));
    CHECK(guarded.finite());
}

TEST_CASE(fullbody_ik_retarget_lod_foot_contact_exclusion) {
    Skeleton source = make_humanoid();
    const Skeleton target = make_humanoid();
    // kToeL is the prefix end: left foot stays active, right foot is stripped.
    source.set_active_bones(kToeL);

    RetargetMap map;
    REQUIRE(map.build_by_name(source, target));
    REQUIRE(map.add_foot_contact(source, target, "foot_l", "foot_l"));
    REQUIRE(map.add_foot_contact(source, target, "foot_r", "foot_r"));
    RetargetMap left_only;
    REQUIRE(left_only.build_by_name(source, target));
    REQUIRE(left_only.add_foot_contact(source, target, "foot_l", "foot_l"));

    Pose source_pose = bind_pose(source);
    TwoBoneIkSettings lift;
    lift.target = position(source_pose, source, kFootL) + Vec3{0.0f, 0.2f, 0.0f};
    lift.alpha = 1.0f;
    REQUIRE(solve_two_bone(source_pose, source, kThighL, kCalfL, kFootL, lift));

    const std::array<u8, 2> both_contact{1, 1};
    const std::array<u8, 1> left_contact{1};
    RetargetOptions off;
    RetargetOptions on = off;
    on.respect_source_lod = true;

    Pose unguarded = bind_pose(target);
    REQUIRE(map.apply(source_pose, source, unguarded, target, off, both_contact));
    CHECK(map.lod_stats().contacts_used == 2);

    Pose guarded = bind_pose(target);
    REQUIRE(map.apply(source_pose, source, guarded, target, on, both_contact));
    CHECK(map.lod_stats().contacts_used == 1);

    Pose oracle = bind_pose(target);
    REQUIRE(left_only.apply(source_pose, source, oracle, target, on, left_contact));
    CHECK(left_only.lod_stats().contacts_used == 1);
    CHECK_NEAR(guarded.local[kRoot].position.y, oracle.local[kRoot].position.y, 1.0e-5f);
    CHECK_NEAR(unguarded.local[kRoot].position.y, oracle.local[kRoot].position.y * 0.5f, 1.0e-5f);
}

TEST_CASE(fullbody_ik_retarget_lod_skips_unsafe_chain) {
    Skeleton source = make_humanoid();
    const Skeleton target = make_humanoid(1.2f);
    std::array<IkRetargetChainPair, 1> chains{};
    chains[0].source_start = hash_name("root");
    chains[0].source_end = hash_name("head");
    chains[0].target_start = chains[0].source_start;
    chains[0].target_end = chains[0].source_end;

    IkRetargeter retargeter;
    REQUIRE(retargeter.build_by_name(source, target, chains));
    CHECK(retargeter.chain_count() == 1);

    Pose source_pose = bind_pose(source);
    source_pose.local[kHead].rotation = Quat::from_axis_angle(Vec3::unit_z(), radians(75.0f));
    // Compact-pose cut via Pose::active only. Skeleton::active_bones() stays
    // full so compose_global() initializes every scratch global: the opt-out
    // comparison reads a stale but initialized goal, never uninitialized stack.
    source_pose.active = kHead;

    RetargetOptions off;
    RetargetOptions on = off;
    on.respect_source_lod = true;

    const Mat4 bind_head = rig_global_matrix(bind_pose(target), target, kHead);
    Pose guarded = bind_pose(target);
    REQUIRE(retargeter.apply(source_pose, source, guarded, target, on));
    CHECK(retargeter.lod_stats().skipped_chains == 1);
    CHECK(guarded.finite());
    CHECK(matrix_near(rig_global_matrix(guarded, target, kHead), bind_head, 1.0e-6f));

    Pose stale = bind_pose(target);
    REQUIRE(retargeter.apply(source_pose, source, stale, target, off));
    CHECK(!matrix_near(rig_global_matrix(stale, target, kHead), bind_head, 1.0e-3f));
    CHECK(retargeter.lod_stats().skipped_chains == 0);
}

TEST_CASE(fullbody_ik_retarget_lod_failure_and_toggle) {
    Skeleton source = make_humanoid();
    const Skeleton target = make_humanoid(1.1f);
    source.set_active_bones(kHead);
    RetargetMap map;
    REQUIRE(map.build_by_name(source, target));

    Pose source_pose = bind_pose(source);
    source_pose.local[kHead].rotation = Quat::from_axis_angle(Vec3::unit_z(), radians(60.0f));

    RetargetOptions off;
    RetargetOptions on = off;
    on.respect_source_lod = true;

    Pose v1 = bind_pose(target);
    REQUIRE(map.apply(source_pose, source, v1, target, off));
    Pose guarded = bind_pose(target);
    REQUIRE(map.apply(source_pose, source, guarded, target, on));
    CHECK(!pose_bits_equal(v1, guarded));

    Pose restored = bind_pose(target);
    REQUIRE(map.apply(source_pose, source, restored, target, off));
    CHECK(pose_bits_equal(v1, restored));

    Pose short_pose;
    short_pose.resize(4);
    Pose failed = bind_pose(target);
    failed.local[kRoot].position = {9.0f, 9.0f, 9.0f};
    CHECK(!map.apply(short_pose, source, failed, target, on));
    CHECK(pose_bits_equal(failed, bind_pose(target)));
    CHECK(stats_equal(map.lod_stats(), zero_stats()));

    Pose first = bind_pose(target);
    Pose second = bind_pose(target);
    REQUIRE(map.apply(source_pose, source, first, target, on));
    const RetargetLodStats first_stats = map.lod_stats();
    REQUIRE(map.apply(source_pose, source, second, target, on));
    CHECK(stats_equal(first_stats, map.lod_stats()));
    CHECK(pose_bits_equal(first, second));
}

TEST_CASE(fullbody_ik_fabrik_reaches_a_target_on_the_chain_line) {
    // A straight chain reaching for a point on its own axis is a fixed point of every FABRIK
    // pass: the backward rebuild pins the tip and walks back down the same line, the forward
    // pass re-pins the root and rebuilds the same straight line, so the effector never folds
    // and stays `total - target` short of a target it could easily reach. Measured on this
    // 5 x 0.4 chain before the seed: reach 0.8 -> error 0.1, reach 0.6 -> error 0.3,
    // reach 0.3 -> error 0.3.
    const Skeleton skeleton = make_chain_skeleton();
    for (const f32 reach : {1.20f, 0.80f, 0.60f, 0.30f}) {
        Pose pose = bind_pose(skeleton);
        ChainIkSettings settings;
        settings.target = {0.0f, reach, 0.0f}; // straight up the bind axis of the chain
        settings.max_iterations = 24;

        REQUIRE(solve_fabrik(pose, skeleton, kChainRoot, kChain4, settings));
        CHECK(distance(position(pose, skeleton, kChain4), settings.target) < 2.0e-3f);
        check_chain_lengths(pose, skeleton, {kChainRoot, kChain1, kChain2, kChain3, kChain4}, 0.4f);
        CHECK_NEAR(position(pose, skeleton, kChainRoot).y, 0.0f, 1.0e-6f);
    }
}

TEST_CASE(fullbody_ik_ccd_cannot_fold_a_target_on_the_chain_line) {
    // Documented limitation, pinned so it cannot change silently: CCD's step only aligns
    // directions, so with the chain on the target line every joint reports zero error and
    // nothing folds. The effector keeps pointing at the target while staying 0.6 short of it
    // and the solve still reports success - callers must pick FABRIK for these poses.
    const Skeleton skeleton = make_chain_skeleton();
    Pose pose = bind_pose(skeleton);
    ChainIkSettings settings;
    settings.target = {0.0f, 0.6f, 0.0f};
    settings.max_iterations = 64;
    settings.ccd_max_angle = 0.4f;
    REQUIRE(solve_ccd(pose, skeleton, kChainRoot, kChain4, settings));

    const Vec3 end = position(pose, skeleton, kChain4);
    CHECK_NEAR(end.y, 1.6f, 1.0e-3f); // still fully extended
    CHECK_NEAR(distance(end, settings.target), 1.0f, 2.0e-3f);
    check_chain_lengths(pose, skeleton, {kChainRoot, kChain1, kChain2, kChain3, kChain4}, 0.4f);

    // The same target through FABRIK lands on it, which is what callers should use.
    Pose fabrik_pose = bind_pose(skeleton);
    REQUIRE(solve_fabrik(fabrik_pose, skeleton, kChainRoot, kChain4, settings));
    CHECK(distance(position(fabrik_pose, skeleton, kChain4), settings.target) < 2.0e-3f);
}
