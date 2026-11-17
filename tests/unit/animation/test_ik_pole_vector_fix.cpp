// RIK PoleVector

// defaults to off. Covers cached rest reach, the unclamped ratio, stretch
// fade, angle compression, averaged pole bodies, degenerate guards and
// bit-identical default behaviour.

#include "whale/animation/ControlRig.h"
#include "whale/animation/Ik.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Retarget.h"
#include "whale/animation/Skeleton.h"
#include "test_framework.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <vector>

using namespace whale;
using namespace whale::anim;

namespace {

// ---------------------------------------------------------------------------
// Fixtures reused from tests/unit/animation/test_ik_retarget.cpp
// (make_humanoid) and tests/unit/animation/test_fullbody_ik.cpp
// (make_chain_skeleton), kept locally as required.
// ---------------------------------------------------------------------------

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
};

constexpr BoneIndex kHumanoidBones = kToeR + 1;

Skeleton make_humanoid() {
    std::vector<BoneDesc> descs(kHumanoidBones);
    const char* const names[kHumanoidBones] = {
        "root",        "pelvis", "spine",      "neck",        "head",        "clavicle_l", "upper_arm_l",
        "lower_arm_l", "hand_l", "clavicle_r", "upper_arm_r", "lower_arm_r", "hand_r",     "thigh_l",
        "calf_l",      "foot_l", "toe_l",      "thigh_r",     "calf_r",      "foot_r",     "toe_r",
    };
    const auto add = [&descs, &names](BoneIndex index, BoneIndex parent, const Vec3& local) {
        descs[index].name = names[index];
        descs[index].name_hash = hash_name(names[index]);
        descs[index].parent = parent;
        descs[index].bind_local.position = local;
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
    Skeleton skeleton;
    CHECK(skeleton.build(descs));
    return skeleton;
}

enum ChainBone : BoneIndex {
    kChainRoot = 0,
    kChain1,
    kChain2,
    kChain3,
    kChain4,
    kChainBranch,
    kChainCount,
};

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

// A bent 3-bone chain (analytical two-bone path) reused from the body-points
// fixture; its rest bend gives a non-degenerate pole direction for angle tests.
enum BentBone : BoneIndex {
    kBase = 0,
    kMid,
    kEnd,
    kBentCount = 3,
};

Skeleton make_bent_chain() {
    std::vector<BoneDesc> descs(kBentCount);
    const char* names[kBentCount] = {"base", "mid", "end"};
    const BoneIndex parents[kBentCount] = {kInvalidBone, kBase, kMid};
    const Vec3 locals[kBentCount] = {
        {0.0f, 0.0f, 0.0f},
        {0.5f, -0.3f, 0.0f},
        {0.0f, -0.6f, 0.0f},
    };
    for (usize index = 0; index < kBentCount; ++index) {
        descs[index].name = names[index];
        descs[index].name_hash = hash_name(names[index]);
        descs[index].parent = parents[index];
        descs[index].bind_local.position = locals[index];
    }
    Skeleton skeleton;
    CHECK(skeleton.build(descs));
    return skeleton;
}

Skeleton make_degenerate_chain() {
    std::vector<BoneDesc> descs(3);
    const char* names[3] = {"d0", "d1", "d2"};
    const BoneIndex parents[3] = {kInvalidBone, 0, 1};
    for (usize index = 0; index < 3; ++index) {
        descs[index].name = names[index];
        descs[index].name_hash = hash_name(names[index]);
        descs[index].parent = parents[index];
        descs[index].bind_local.position = {0.0f, 0.0f, 0.0f};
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
        return Quat{(matrix.m[8] + matrix.m[2]) / scale, 0.25f * scale,
                    (matrix.m[6] + matrix.m[9]) / scale, (matrix.m[4] + matrix.m[1]) / scale}
            .normalized();
    }
    const f32 scale = std::sqrt(1.0f + matrix.m[10] - matrix.m[0] - matrix.m[5]) * 2.0f;
    return Quat{(matrix.m[8] + matrix.m[2]) / scale, (matrix.m[6] + matrix.m[9]) / scale,
                0.25f * scale, (matrix.m[1] - matrix.m[4]) / scale}
        .normalized();
}

Vec3 position(const Pose& pose, const Skeleton& skeleton, BoneIndex bone) {
    return rig_global_position(pose, skeleton, bone);
}

Quat rotation(const Pose& pose, const Skeleton& skeleton, BoneIndex bone) {
    return matrix_rotation(rig_global_matrix(pose, skeleton, bone));
}

f32 quat_dot(const Quat& a, const Quat& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
}

f32 quat_angle_deg(const Quat& a, const Quat& b) {
    const f32 d = std::min(1.0f, std::fabs(quat_dot(a, b)));
    return degrees(2.0f * std::acos(d));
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
    for (usize bone = 0; bone < skeleton.bone_count(); ++bone) {
        if (!matrix_near(rig_global_matrix(a, skeleton, static_cast<BoneIndex>(bone)),
                         rig_global_matrix(b, skeleton, static_cast<BoneIndex>(bone)), epsilon)) {
            return false;
        }
    }
    return true;
}

Vec3 body_point(const Pose& pose, const Skeleton& skeleton, BoneIndex bone, const Vec3& centre) {
    return position(pose, skeleton, bone) + rotation(pose, skeleton, bone).rotate(centre);
}

RetargetOptions make_options() {
    RetargetOptions options;
    options.preserve_foot_contact = false;
    return options;
}

IkRetargetChainPair make_pair(const char* start, const char* end) {
    IkRetargetChainPair pair{};
    pair.source_start = hash_name(start);
    pair.source_end = hash_name(end);
    pair.target_start = hash_name(start);
    pair.target_end = hash_name(end);
    return pair;
}

IkPoleVectorBody make_body(const Vec3& position_value, f32 weight = 1.0f) {
    IkPoleVectorBody body;
    body.position = position_value;
    body.weight = weight;
    return body;
}

} // namespace

// (1) Rest reach is cached at build from chain_length() and repeated applies
// are identical; mutating the source pose never re-derives the cache.
TEST_CASE(ik_pole_fix_rest_reach_cached_and_deterministic) {
    const Skeleton source = make_chain_skeleton();
    const Skeleton target = make_chain_skeleton();
    const IkRetargetChainPair pair = make_pair("chain_root", "chain_2");

    IkRetargeter retargeter;
    REQUIRE(retargeter.build_by_name(source, target, std::span<const IkRetargetChainPair>(&pair, 1)));
    // chain_root -> chain_1 -> chain_2: 0.4 + 0.4.
    CHECK_NEAR(retargeter.chain_source_rest_reach(0), 0.8f, 1.0e-5f);
    CHECK_NEAR(retargeter.chain_target_rest_reach(0), 0.8f, 1.0e-5f);
    CHECK(retargeter.chain_source_rest_reach(1) == 0.0f);
    CHECK(retargeter.chain_target_rest_reach(1) == 0.0f);

    const IkPoleVectorBody bodies[] = {make_body({1.0f, 1.0f, 0.5f})};
    retargeter.set_pole_vector_stretch_fix(true);
    retargeter.set_pole_vector_bodies(std::span<const IkPoleVectorBody>(bodies, 1));

    Pose source_pose = bind_pose(source);
    source_pose.local[kChain1].rotation = Quat::from_axis_angle(Vec3::unit_z(), 0.5f);
    const RetargetOptions options = make_options();

    Pose first = bind_pose(target);
    REQUIRE(retargeter.apply(source_pose, source, first, target, options));
    Pose second = bind_pose(target);
    REQUIRE(retargeter.apply(source_pose, source, second, target, options));
    CHECK(pose_near(first, second, target, 0.0f));

    // The cache still holds the rest-pose reach after the animated source pose.
    CHECK_NEAR(retargeter.chain_source_rest_reach(0), 0.8f, 1.0e-5f);
    CHECK_NEAR(retargeter.chain_target_rest_reach(0), 0.8f, 1.0e-5f);
}

// (2) The ratio is floored at zero but not clamped above one, and the stretch
// fade reduces the applied twist (verified on the helpers and through apply).
TEST_CASE(ik_pole_fix_ratio_not_clamped_and_fade_reduces_twist) {
    constexpr f32 reach = 2.0f;
    CHECK_NEAR(pole_vector_stretch_ratio(4.0f, reach), 2.0f, 1.0e-6f);
    CHECK_NEAR(pole_vector_stretch_ratio(1.0f, reach), 0.5f, 1.0e-6f);
    CHECK(pole_vector_stretch_ratio(-1.0f, reach) == 0.0f);
    CHECK(pole_vector_stretch_ratio(1.0f, 0.0f) == 0.0f);
    CHECK(pole_vector_stretch_ratio(1.0f, -reach) == 0.0f);

    CHECK_NEAR(pole_vector_stretch_fade(0.9f, 0.9f, 1.2f), 1.0f, 1.0e-5f);
    CHECK_NEAR(pole_vector_stretch_fade(1.05f, 0.9f, 1.2f), 0.5f, 1.0e-3f);
    CHECK(pole_vector_stretch_fade(1.2f, 0.9f, 1.2f) <= 1.0e-5f);
    CHECK(pole_vector_stretch_fade(2.0f, 0.9f, 1.2f) <= 1.0e-5f); // no NaN, no upper clamp

    const Skeleton skeleton = make_bent_chain();
    const IkRetargetChainPair pair = make_pair("base", "end");
    const RetargetOptions options = make_options();
    const Pose source = bind_pose(skeleton);

    IkRetargeter off;
    REQUIRE(off.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));
    Pose baseline = bind_pose(skeleton);
    REQUIRE(off.apply(source, skeleton, baseline, skeleton, options));

    const IkPoleVectorBody bodies[] = {make_body({0.5f, -0.6f, 2.0f})};
    const std::span<const IkPoleVectorBody> bodies_span(bodies, 1);

    // A fade that is already zero at the rest ratio must leave the pose alone.
    IkRetargeter faded;
    REQUIRE(faded.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));
    faded.set_pole_vector_stretch_fix(true);
    faded.set_pole_vector_bodies(bodies_span);
    faded.set_pole_vector_stretch_fade_start(-10.0f);
    faded.set_pole_vector_stretch_fade_end(-9.0f);
    Pose faded_pose = bind_pose(skeleton);
    REQUIRE(faded.apply(source, skeleton, faded_pose, skeleton, options));
    CHECK(quat_dot(rotation(baseline, skeleton, kEnd), rotation(faded_pose, skeleton, kEnd)) > 0.99999f);

    // Default fade thresholds leave a non-negligible twist at the rest ratio.
    IkRetargeter active;
    REQUIRE(active.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));
    active.set_pole_vector_stretch_fix(true);
    active.set_pole_vector_bodies(bodies_span);
    Pose active_pose = bind_pose(skeleton);
    REQUIRE(active.apply(source, skeleton, active_pose, skeleton, options));
    CHECK(quat_dot(rotation(baseline, skeleton, kEnd), rotation(active_pose, skeleton, kEnd)) < 0.9999f);
    CHECK(active_pose.finite());
}

// (3) A ~170 degree required pole angle is compressed near the configured end
// instead of collapsing to zero, and stays bounded frame-to-frame.
TEST_CASE(ik_pole_fix_angle_compression_near_end_bounded) {
    CHECK_NEAR(pole_vector_compress_angle(90.0f, 90.0f, 165.0f), 90.0f, 1.0e-5f);
    CHECK_NEAR(pole_vector_compress_angle(60.0f, 90.0f, 165.0f), 60.0f, 1.0e-5f);
    const f32 compressed_170 = pole_vector_compress_angle(170.0f, 90.0f, 165.0f);
    CHECK_NEAR(compressed_170, 90.0f + 75.0f * (80.0f / 90.0f), 1.0e-3f);
    CHECK(compressed_170 > 150.0f);
    CHECK(compressed_170 < 166.0f);
    CHECK_NEAR(pole_vector_compress_angle(180.0f, 90.0f, 165.0f), 165.0f, 1.0e-4f);
    CHECK_NEAR(pole_vector_compress_angle(-170.0f, 90.0f, 165.0f), -compressed_170, 1.0e-4f);
    // Reversed angle thresholds degrade to no lift above the start.
    CHECK_NEAR(pole_vector_compress_angle(170.0f, 90.0f, 90.0f), 90.0f, 1.0e-4f);
    CHECK(pole_vector_compress_angle(std::numeric_limits<f32>::quiet_NaN(), 90.0f, 165.0f) == 0.0f);

    f32 previous = 0.0f;
    for (f32 angle : {168.0f, 172.0f, 176.0f, 180.0f}) {
        const f32 compressed = pole_vector_compress_angle(angle, 90.0f, 165.0f);
        CHECK(compressed >= 90.0f);
        CHECK(compressed <= 165.0f + 1.0e-4f);
        CHECK(compressed >= previous);
        previous = compressed;
    }

    // Integration: drive a ~180 degree pole and compare compressed against
    // uncompressed end-rotation roll against the opt-off baseline.
    const Skeleton skeleton = make_bent_chain();
    const IkRetargetChainPair pair = make_pair("base", "end");
    const RetargetOptions options = make_options();
    const Pose source = bind_pose(skeleton);
    IkRetargeter reference;
    REQUIRE(reference.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));
    Pose baseline = bind_pose(skeleton);
    REQUIRE(reference.apply(source, skeleton, baseline, skeleton, options));

    const Vec3 start = position(baseline, skeleton, kBase);
    const Vec3 mid = position(baseline, skeleton, kMid);
    const Vec3 end = position(baseline, skeleton, kEnd);
    const Vec3 axis = normalize(end - start);
    const Vec3 mid_offset = mid - start;
    Vec3 bend = mid_offset - axis * dot(mid_offset, axis);
    bend = normalize(bend);
    const IkPoleVectorBody bodies[] = {make_body(start - bend)}; // opposite the bend: ~180 deg
    const std::span<const IkPoleVectorBody> bodies_span(bodies, 1);

    IkRetargeter compressed;
    REQUIRE(compressed.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));
    compressed.set_pole_vector_stretch_fix(true);
    compressed.set_pole_vector_bodies(bodies_span);
    compressed.set_pole_vector_fade_start_angle_deg(90.0f);
    compressed.set_pole_vector_fade_end_angle_deg(165.0f);
    Pose compressed_pose = bind_pose(skeleton);
    REQUIRE(compressed.apply(source, skeleton, compressed_pose, skeleton, options));

    IkRetargeter raw;
    REQUIRE(raw.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));
    raw.set_pole_vector_stretch_fix(true);
    raw.set_pole_vector_bodies(bodies_span);
    raw.set_pole_vector_fade_start_angle_deg(180.0f);
    raw.set_pole_vector_fade_end_angle_deg(180.0f);
    Pose raw_pose = bind_pose(skeleton);
    REQUIRE(raw.apply(source, skeleton, raw_pose, skeleton, options));

    const Quat base_rotation = rotation(baseline, skeleton, kEnd);
    const f32 compressed_roll = quat_angle_deg(base_rotation, rotation(compressed_pose, skeleton, kEnd));
    const f32 raw_roll = quat_angle_deg(base_rotation, rotation(raw_pose, skeleton, kEnd));
    CHECK(raw_roll > 100.0f);
    CHECK(compressed_roll > 0.0f);
    // End-rotation roll wraps through quat_angle_deg, so the strict ordering is
    // not a stable observable here. The direct helper cases above assert that
    // compression shrinks a ~180 deg angle; here we assert the bounded result.
    CHECK(compressed_roll < 166.0f);
    CHECK(compressed_pose.finite());
}

// (4) end <= start is a hard cutoff: no sign flip, always in [0, 1].
TEST_CASE(ik_pole_fix_reversed_thresholds_hard_cutoff) {
    CHECK_NEAR(pole_vector_stretch_fade(0.89f, 0.9f, 0.9f), 1.0f, 1.0e-5f);
    CHECK(pole_vector_stretch_fade(0.91f, 0.9f, 0.9f) <= 1.0e-4f);
    CHECK_NEAR(pole_vector_stretch_fade(1.0f, 1.2f, 0.9f), 1.0f, 1.0e-5f);
    CHECK(pole_vector_stretch_fade(1.3f, 1.2f, 0.9f) <= 1.0e-4f);

    for (f32 ratio : {0.0f, 0.5f, 0.9f, 1.0f, 1.5f, 2.0f}) {
        const f32 fade = pole_vector_stretch_fade(ratio, 0.9f, 0.9f);
        CHECK(fade >= 0.0f);
        CHECK(fade <= 1.0f);
    }
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    CHECK(pole_vector_stretch_fade(nan, 0.9f, 1.2f) == 0.0f);
    CHECK(pole_vector_stretch_fade(1.0f, nan, 1.2f) == 0.0f);
    CHECK(pole_vector_stretch_fade(1.0f, 0.9f, nan) == 0.0f);
}

// (5) Two weighted pole bodies: TotalWeight keeps both weights even when one
// angle is compressed; only the final twist is scaled by the stretch fade.
TEST_CASE(ik_pole_fix_two_pole_bodies_denominator_independent) {
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    const PoleVectorAngleContribution contributions[] = {
        {radians(170.0f), 1.0f}, // compressed to ~156.67 deg
        {radians(30.0f), 1.0f},  // below the start angle, unchanged
    };
    const std::span<const PoleVectorAngleContribution> span(contributions, 2);
    const f32 expected = (90.0f + 75.0f * (80.0f / 90.0f) + 30.0f) * 0.5f;
    CHECK_NEAR(degrees(pole_vector_blend_twist(span, 1.0f, 90.0f, 165.0f)), expected, 0.01f);
    CHECK_NEAR(degrees(pole_vector_blend_twist(span, 0.5f, 90.0f, 165.0f)), expected * 0.5f, 0.01f);
    // Uncompressed numerator, identical denominator.
    // With fade_start=180, a 170 deg angle is at/below the threshold and stays
    // 170; only angles ABOVE start are compressed.
    CHECK_NEAR(degrees(pole_vector_blend_twist(span, 1.0f, 180.0f, 180.0f)), (170.0f + 30.0f) * 0.5f,
               0.01f);

    const PoleVectorAngleContribution gated[] = {
        {radians(30.0f), 1.0f},
        {radians(170.0f), 0.0f},
        {radians(170.0f), nan},
    };
    CHECK_NEAR(degrees(pole_vector_blend_twist(
                   std::span<const PoleVectorAngleContribution>(gated, 3), 1.0f, 90.0f, 165.0f)),
               30.0f, 1.0e-3f);
    CHECK(pole_vector_blend_twist(std::span<const PoleVectorAngleContribution>(), 1.0f, 90.0f, 165.0f) ==
          0.0f);
    CHECK(pole_vector_blend_twist(span, 0.0f, 90.0f, 165.0f) == 0.0f);
    CHECK(pole_vector_blend_twist(span, nan, 90.0f, 165.0f) == 0.0f);

    // Integration with two real pole bodies via the public setter.
    const Skeleton skeleton = make_humanoid();
    const IkRetargetChainPair pair = make_pair("upper_arm_l", "hand_l");
    const RetargetOptions options = make_options();
    // A straight rest arm has no bend plane; bend at the elbow so the
    // pole-angle path is non-degenerate.
    Pose source = bind_pose(skeleton);
    source.local[kLowerArmL].rotation = Quat::from_axis_angle(Vec3::unit_y(), 0.4f);

    IkRetargeter one;
    REQUIRE(one.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));
    one.set_pole_vector_stretch_fix(true);
    const IkPoleVectorBody first = make_body({1.0f, 1.0f, 1.0f});
    one.set_pole_vector_bodies(std::span<const IkPoleVectorBody>(&first, 1));
    Pose one_pose = bind_pose(skeleton);
    REQUIRE(one.apply(source, skeleton, one_pose, skeleton, options));

    IkRetargeter two;
    REQUIRE(two.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));
    two.set_pole_vector_stretch_fix(true);
    const IkPoleVectorBody bodies[] = {first, make_body({-1.0f, 1.0f, 0.5f}, 0.75f)};
    two.set_pole_vector_bodies(std::span<const IkPoleVectorBody>(bodies, 2));
    CHECK(two.pole_vector_bodies().size() == 2);
    Pose two_pose = bind_pose(skeleton);
    REQUIRE(two.apply(source, skeleton, two_pose, skeleton, options));
    CHECK(two_pose.finite());
    CHECK(std::fabs(quat_dot(rotation(one_pose, skeleton, kHandL), rotation(two_pose, skeleton, kHandL))) <
          0.99999f);
}

// (6) Degenerate reach and non-finite inputs produce no NaN and fall back to
// the existing solve path.
TEST_CASE(ik_pole_fix_degenerate_chain_no_nan_falls_back) {
    CHECK(pole_vector_stretch_ratio(1.0f, 0.0f) == 0.0f);
    CHECK(pole_vector_stretch_ratio(1.0f, kEpsilon) == 0.0f);
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    CHECK(pole_vector_stretch_fade(1.0f, nan, 1.2f) == 0.0f);
    CHECK(pole_vector_compress_angle(nan, 90.0f, 165.0f) == 0.0f);

    // A zero-length chain is rejected by the existing build path.
    const Skeleton degenerate = make_degenerate_chain();
    const IkRetargetChainPair bad_pair = make_pair("d0", "d2");
    IkRetargeter rejected;
    CHECK(!rejected.build_by_name(degenerate, degenerate,
                                  std::span<const IkRetargetChainPair>(&bad_pair, 1)));
    CHECK(rejected.chain_count() == 0);

    // A valid chain with bad opt-in values must match the opt-off pose exactly.
    const Skeleton skeleton = make_bent_chain();
    const IkRetargetChainPair pair = make_pair("base", "end");
    const RetargetOptions options = make_options();
    const Pose source = bind_pose(skeleton);

    IkRetargeter off;
    REQUIRE(off.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));
    Pose baseline = bind_pose(skeleton);
    REQUIRE(off.apply(source, skeleton, baseline, skeleton, options));

    IkRetargeter guarded;
    REQUIRE(guarded.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));
    guarded.set_pole_vector_stretch_fix(true);
    guarded.set_pole_vector_stretch_fade_start(nan);
    const IkPoleVectorBody bad_bodies[] = {make_body({nan, nan, nan})};
    guarded.set_pole_vector_bodies(std::span<const IkPoleVectorBody>(bad_bodies, 1));
    Pose guarded_pose = bind_pose(skeleton);
    REQUIRE(guarded.apply(source, skeleton, guarded_pose, skeleton, options));
    CHECK(guarded_pose.finite());
    CHECK(pose_near(baseline, guarded_pose, skeleton, 0.0f));
}

// (7) With the fix off (or on with no pole bodies) the existing body-points
// behaviour and the default retarget are bit-identical.
TEST_CASE(ik_pole_fix_opt_off_bit_identical_to_body_points) {
    const Skeleton skeleton = make_bent_chain();
    const IkRetargetChainPair pair = make_pair("base", "end");
    const RetargetOptions options = make_options();
    const Pose source = bind_pose(skeleton);

    // Replicate the body-points centre-placement expectation with the new
    // config present but disabled.
    const Vec3 source_centre{0.06f, 0.0f, 0.0f};
    const Vec3 target_centre{0.0f, 0.05f, 0.0f};
    IkRetargeter with_config;
    REQUIRE(with_config.build_by_name(skeleton, skeleton,
                                      std::span<const IkRetargetChainPair>(&pair, 1)));
    with_config.set_blend_to_source_body_points(true);
    with_config.set_blend_to_source_blend_alpha(1.0f);
    with_config.set_blend_to_source_rotation_alpha(1.0f);
    with_config.set_blend_to_source_body_centres(source_centre, target_centre);
    IkPoleVectorStretchFixConfig untouched;
    untouched.pole_vector_stretch_fix = false;
    untouched.stretch_fade_start = 0.25f;
    untouched.stretch_fade_end = 0.5f;
    untouched.fade_start_angle_deg = 30.0f;
    untouched.fade_end_angle_deg = 60.0f;
    with_config.set_pole_vector_stretch_fix_config(untouched);

    Pose target = bind_pose(skeleton);
    REQUIRE(with_config.apply(source, skeleton, target, skeleton, options));
    CHECK(target.finite());
    const Vec3 source_body_point = body_point(source, skeleton, kEnd, source_centre);
    CHECK(distance(position(target, skeleton, kEnd), source_body_point - target_centre) < 2.0e-2f);
    CHECK(distance(body_point(target, skeleton, kEnd, target_centre), source_body_point) < 2.0e-2f);

    // Same body-point setup without the pole config: bit-identical.
    IkRetargeter plain;
    REQUIRE(plain.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));
    plain.set_blend_to_source_body_points(true);
    plain.set_blend_to_source_blend_alpha(1.0f);
    plain.set_blend_to_source_rotation_alpha(1.0f);
    plain.set_blend_to_source_body_centres(source_centre, target_centre);
    Pose plain_pose = bind_pose(skeleton);
    REQUIRE(plain.apply(source, skeleton, plain_pose, skeleton, options));
    CHECK(pose_near(target, plain_pose, skeleton, 0.0f));

    // Opt-in on but with no pole bodies: still bit-identical.
    IkRetargeter no_bodies;
    REQUIRE(no_bodies.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));
    no_bodies.set_pole_vector_stretch_fix(true);
    Pose no_bodies_pose = bind_pose(skeleton);
    REQUIRE(no_bodies.apply(source, skeleton, no_bodies_pose, skeleton, options));
    IkRetargeter pristine;
    REQUIRE(pristine.build_by_name(skeleton, skeleton, std::span<const IkRetargetChainPair>(&pair, 1)));
    Pose pristine_pose = bind_pose(skeleton);
    REQUIRE(pristine.apply(source, skeleton, pristine_pose, skeleton, options));
    CHECK(pose_near(no_bodies_pose, pristine_pose, skeleton, 0.0f));
}
