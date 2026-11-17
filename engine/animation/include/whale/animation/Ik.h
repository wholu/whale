#pragma once

#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"

#include <array>
#include <span>

namespace whale::anim {

inline constexpr u8 kIkMaxChainBones = 16;

// Shortest rotation that maps `from` onto `to`. Handles the antiparallel case.
[[nodiscard]] Quat quat_from_to(const Vec3& from, const Vec3& to);

// Extended analytical two-bone settings. Targets and the pole are model-space.
// `twist` rotates the end bone about the root->target direction (radians) and
// therefore never moves the end-effector. `allow_stretch` scales both limb
// segments uniformly, clamped to [stretch_min, stretch_max]; the default 1.0
// disables reach extension. `alpha` slerps each solved local rotation from the
// input pose, so alpha 0 is an exact no-op and alpha 1 is the full solve.
struct TwoBoneIkSettings {
    Vec3 target{};
    Vec3 pole{};
    f32 twist = 0.0f;
    f32 alpha = 1.0f;
    bool allow_stretch = false;
    f32 stretch_min = 0.75f;
    f32 stretch_max = 1.25f;
};

// ---------------------------------------------------------------------------
// RIK pole-vector stretch/angle fix (opt-in, pure math)
// ---------------------------------------------------------------------------

// in Whale
// style. These helpers carry no pose state: the retargeter caches the rest
// reach at build time and feeds the per-frame start-to-end distance here.
// They are exposed so the math is directly testable and so no call site
// re-derives the formulas.

// current start-to-end distance / cached rest reach. Floored at zero but
// deliberately NOT clamped above one: an earlier op may legitimately lengthen
// the chain. A degenerate/non-finite reach returns zero (no divide-by-zero).
[[nodiscard]] f32 pole_vector_stretch_ratio(f32 current_distance, f32 max_reach) noexcept;

// 1 - clamp((ratio - start) / (max(end, start) - start + epsilon), 0, 1).
// max(end, start) makes end <= start a hard cutoff at `start` (never a sign
// flip); non-finite inputs fail closed to zero stretch fade.
[[nodiscard]] f32 pole_vector_stretch_fade(f32 ratio, f32 fade_start, f32 fade_end) noexcept;

// Signed required pole angle in degrees. Values above fade_start_deg are
// mapped linearly from [start, 180] onto [start, max(end, start)] instead of
// collapsing to zero; values at/below the start are returned unchanged.
[[nodiscard]] f32 pole_vector_compress_angle(f32 angle_deg, f32 fade_start_deg,
                                             f32 fade_end_deg) noexcept;

// One weighted pole-body angle about the solved chain axis (radians).
struct PoleVectorAngleContribution {
    f32 angle_rad = 0.0f;
    f32 weight = 0.0f;
};

// Weighted mean of compressed angles. The denominator is the sum of RAW
// weights (the reference's TotalWeight), independent of both the angle compression and
// the stretch fade; only the final twist is scaled by global_stretch_fade.
// Returns zero unless both total weight and stretch fade are non-negligible.
[[nodiscard]] f32 pole_vector_blend_twist(std::span<const PoleVectorAngleContribution> contributions,
                                          f32 global_stretch_fade, f32 fade_start_deg,
                                          f32 fade_end_deg) noexcept;

struct FootIkSettings {
    Vec3 target{};
    Vec3 ground_normal{0.0f, 1.0f, 0.0f};
    Vec3 foot_up_axis{0.0f, 1.0f, 0.0f};
    f32 normal_alpha = 1.0f;
    f32 alpha = 1.0f;
};

// Analytical solve in model space. Requires mid.parent == root and
// end.parent == mid. Root and mid local rotations are slerped toward the solved
// orientation by alpha; the end translation is left untouched because the chain
// bone lengths are preserved. The root never moves.
[[nodiscard]] bool solve_two_bone(Pose& pose, const Skeleton& skeleton, BoneIndex root, BoneIndex mid,
                                  BoneIndex end, const Vec3& target, const Vec3& pole, f32 alpha);

[[nodiscard]] bool solve_two_bone(Pose& pose, const Skeleton& skeleton, BoneIndex root, BoneIndex mid,
                                  BoneIndex end, const TwoBoneIkSettings& settings);

// Copy-on-write variants. The input pose is never touched; the returned pose is
// the input pose when the solve fails and no `solved` out-parameter is supplied.
// `solved` reports the equivalent of the in-place solver's return value.
[[nodiscard]] Pose solve_two_bone_pose(const Pose& pose, const Skeleton& skeleton, BoneIndex root,
                                       BoneIndex mid, BoneIndex end,
                                       const TwoBoneIkSettings& settings, bool* solved = nullptr);

// Foot variant: two-bone solve toward `foot_offset` from the animated foot,
// then tilts the foot up axis toward `ground_normal` by `normal_alpha` while
// preserving the animated foot angle relative to the calf.
[[nodiscard]] bool solve_foot_ik(Pose& pose, const Skeleton& skeleton, BoneIndex thigh, BoneIndex calf,
                                 BoneIndex foot, const Vec3& foot_offset, const Vec3& ground_normal,
                                 const Vec3& foot_up_axis, f32 normal_alpha, f32 alpha);

// Target-position foot solve. The target is the desired model-space foot origin.
[[nodiscard]] bool solve_foot_ik(Pose& pose, const Skeleton& skeleton, BoneIndex thigh, BoneIndex calf,
                                 BoneIndex foot, const FootIkSettings& settings);

// Copy-on-write foot solve. Same contract as solve_two_bone_pose().
[[nodiscard]] Pose solve_foot_ik_pose(const Pose& pose, const Skeleton& skeleton, BoneIndex thigh,
                                      BoneIndex calf, BoneIndex foot, const FootIkSettings& settings,
                                      bool* solved = nullptr);

// ---------------------------------------------------------------------------
// Multi-bone chain solvers (FABRIK and CCD)
// ---------------------------------------------------------------------------

enum class IkChainSolver : u8 {
    Fabrik,
    Ccd,
};

struct ChainIkSettings {
    Vec3 target{};
    f32 alpha = 1.0f;
    u16 max_iterations = 12;
 // Stop once the end effector is this close to the target (model units).
    f32 tolerance = 1.0e-3f;
 // CCD only: maximum rotation applied to one joint per iteration. Zero or
 // less disables the clamp. FABRIK ignores it.
    f32 ccd_max_angle = 0.5f;
};

// Walks the parent chain from `tip` up to `root`, writing root-first bone
// indices. Fails when the bones are not on one contiguous chain, the chain
// exceeds kIkMaxChainBones, or the end points coincide.
[[nodiscard]] bool build_ik_chain(const Skeleton& skeleton, BoneIndex root, BoneIndex tip,
                                  std::span<BoneIndex> out, u8& count);

// Iterative FABRIK. The root bone never translates; solved positions are
// converted back to local rotations root-first, so every bone keeps its segment
// length. `alpha` slerps the chain's local rotations from the input pose and is
// an exact no-op at zero. A chain lying exactly on the target line is a fixed
// point of every pass, so the solver seeds a deterministic bend before it
// iterates. Targets folded inside roughly a fifth of the chain length are still
// near the fold singularity and converge slowly: raise `max_iterations` or
// shorten the chain for those.
[[nodiscard]] bool solve_fabrik(Pose& pose, const Skeleton& skeleton, BoneIndex root, BoneIndex tip,
                                const ChainIkSettings& settings);

// Cyclic Coordinate Descent. Rotates each joint from tip-1 down to the root so
// the end effector points at the target, optionally clamping the per-joint step
// with `ccd_max_angle`. Deterministic for a fixed input pose. The step is purely
// angular, so a target lying on the chain line - a straight limb reaching for a
// point along its own axis - is a fixed point: every joint reports zero angular
// error, nothing folds, the effector stays short of a reachable target, and the
// solve still reports success. Use FABRIK for those poses.
[[nodiscard]] bool solve_ccd(Pose& pose, const Skeleton& skeleton, BoneIndex root, BoneIndex tip,
                             const ChainIkSettings& settings);

[[nodiscard]] bool solve_chain_ik(Pose& pose, const Skeleton& skeleton, BoneIndex root, BoneIndex tip,
                                  IkChainSolver solver, const ChainIkSettings& settings);

// ---------------------------------------------------------------------------
// Hand target
// ---------------------------------------------------------------------------

struct HandIkSettings {
    Vec3 target{};
 // Zero uses the pose's current elbow bend direction.
    Vec3 pole{};
 // When set, the hand's model-space rotation is slerped to this orientation
 // after the two-bone solve.
    bool has_rotation = false;
    Quat rotation = Quat::identity();
    f32 alpha = 1.0f;
    bool allow_stretch = false;
    f32 stretch_max = 1.25f;
};

// Two-bone arm solve toward a model-space hand target, then optional hand
// orientation. Requires shoulder -> elbow -> hand.
[[nodiscard]] bool solve_hand_ik(Pose& pose, const Skeleton& skeleton, BoneIndex shoulder, BoneIndex elbow,
                                 BoneIndex hand, const HandIkSettings& settings);

// ---------------------------------------------------------------------------
// Full-body IK
// ---------------------------------------------------------------------------

// Name-based joint bindings. A zero hash falls back to the conventional name
// ("hips"/"pelvis", "spine", "chest"/"neck", ...). Limb bones are optional; a
// missing bone disables that limb without failing the whole rig.
struct FullBodyIkRig {
    u32 hips_name = 0;
    u32 spine_name = 0;
    u32 chest_name = 0;
    u32 left_upper_arm_name = 0;
    u32 left_forearm_name = 0;
    u32 left_hand_name = 0;
    u32 right_upper_arm_name = 0;
    u32 right_forearm_name = 0;
    u32 right_hand_name = 0;
    u32 left_thigh_name = 0;
    u32 left_calf_name = 0;
    u32 left_foot_name = 0;
    u32 right_thigh_name = 0;
    u32 right_calf_name = 0;
    u32 right_foot_name = 0;

    Vec3 left_foot_up_axis{0.0f, 1.0f, 0.0f};
    Vec3 right_foot_up_axis{0.0f, 1.0f, 0.0f};
};

struct FullBodyIkTargets {
    bool has_pelvis = false;
    Vec3 pelvis{};

    bool has_chest = false;
    Vec3 chest{};

    bool has_left_hand = false;
    Vec3 left_hand{};
    bool has_left_hand_pole = false;
    Vec3 left_hand_pole{};
    bool has_left_hand_rotation = false;
    Quat left_hand_rotation = Quat::identity();

    bool has_right_hand = false;
    Vec3 right_hand{};
    bool has_right_hand_pole = false;
    Vec3 right_hand_pole{};
    bool has_right_hand_rotation = false;
    Quat right_hand_rotation = Quat::identity();

    bool has_left_foot = false;
    Vec3 left_foot{};
    Vec3 left_ground_normal{0.0f, 1.0f, 0.0f};
    f32 left_foot_normal_alpha = 1.0f;

    bool has_right_foot = false;
    Vec3 right_foot{};
    Vec3 right_ground_normal{0.0f, 1.0f, 0.0f};
    f32 right_foot_normal_alpha = 1.0f;
};

struct FullBodyIkSettings {
    f32 alpha = 1.0f;
    u16 iterations = 12;
    f32 tolerance = 1.0e-3f;
    bool solve_spine = true;
    bool solve_legs = true;
    bool solve_arms = true;
    bool allow_stretch = false;
    f32 stretch_max = 1.1f;
};

// Full-body pass over a humanoid: pelvis translation, spine chain, then legs and
// arms. Solves run pelvis -> spine -> legs -> arms in a fixed order so the same
// pose and targets always produce the same result. Targets are model-space.
class FullBodyIk {
public:
    bool bind(const Skeleton& skeleton, const FullBodyIkRig& rig = {});
    void unbind();
    [[nodiscard]] bool bound() const noexcept { return skeleton_ != nullptr; }
    [[nodiscard]] const Skeleton* skeleton() const noexcept { return skeleton_; }

    [[nodiscard]] bool has_spine_chain() const noexcept { return spine_count_ >= 2; }
    [[nodiscard]] bool has_left_arm() const noexcept { return left_arm_valid_; }
    [[nodiscard]] bool has_right_arm() const noexcept { return right_arm_valid_; }
    [[nodiscard]] bool has_left_leg() const noexcept { return left_leg_valid_; }
    [[nodiscard]] bool has_right_leg() const noexcept { return right_leg_valid_; }

    bool apply(Pose& pose, const FullBodyIkTargets& targets,
               const FullBodyIkSettings& settings = {}) const;

private:
    const Skeleton* skeleton_ = nullptr;

    BoneIndex hips_ = kInvalidBone;
    BoneIndex spine_ = kInvalidBone;
    BoneIndex chest_ = kInvalidBone;

    BoneIndex left_upper_arm_ = kInvalidBone;
    BoneIndex left_forearm_ = kInvalidBone;
    BoneIndex left_hand_ = kInvalidBone;
    BoneIndex right_upper_arm_ = kInvalidBone;
    BoneIndex right_forearm_ = kInvalidBone;
    BoneIndex right_hand_ = kInvalidBone;
    BoneIndex left_thigh_ = kInvalidBone;
    BoneIndex left_calf_ = kInvalidBone;
    BoneIndex left_foot_ = kInvalidBone;
    BoneIndex right_thigh_ = kInvalidBone;
    BoneIndex right_calf_ = kInvalidBone;
    BoneIndex right_foot_ = kInvalidBone;

    Vec3 left_foot_up_axis_{0.0f, 1.0f, 0.0f};
    Vec3 right_foot_up_axis_{0.0f, 1.0f, 0.0f};

    std::array<BoneIndex, kIkMaxChainBones> spine_chain_{};
    u8 spine_count_ = 0;
    bool left_arm_valid_ = false;
    bool right_arm_valid_ = false;
    bool left_leg_valid_ = false;
    bool right_leg_valid_ = false;
};

} // namespace whale::anim
