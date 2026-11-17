#pragma once

#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"
#include "whale/math/Quat.h"
#include "whale/math/Transform.h"
#include "whale/math/Vec.h"

#include <array>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::anim {

inline constexpr u16 kInvalidRigChain = 0xFFFFu;
inline constexpr u8 kRigMaxChainBones = 5;

// Per-axis filter used by constraints. Unset axes keep the constrained bone's
// input value; set axes take the target value.
enum class RigAxisFilter : u8 {
    None = 0,
    X = 1,
    Y = 2,
    Z = 4,
    All = 7,
};

[[nodiscard]] constexpr RigAxisFilter operator|(RigAxisFilter a, RigAxisFilter b) {
    return static_cast<RigAxisFilter>(static_cast<u8>(a) | static_cast<u8>(b));
}
[[nodiscard]] constexpr bool rig_filter_has(RigAxisFilter filter, u8 axis) {
    return (static_cast<u8>(filter) & axis) != 0;
}

// A named contiguous bone chain. Chains are 2-5 bones long; every bone after the
// first must be the direct child of the previous one. `lengths` are captured
// from the bind pose and are used for validation and debug drawing.
struct RigChain {
    std::string name;
    u8 count = 0;
    std::array<BoneIndex, kRigMaxChainBones> bones{};
    std::array<f32, kRigMaxChainBones> lengths{};
};

enum class RigOpType : u8 {
    TwoBone,
    Foot,
    LookAt,
    Parent,
    Aim,
    Transform,
};

// Flat rig op. The op list is evaluated once per fixed step in declaration
// order; there is no graph, no branching, and no post-load allocation. Targets
// are model-space. Bone references resolve at RigAsset::finalize().
struct RigOp {
    RigOpType type = RigOpType::TwoBone;
    u16 chain = kInvalidRigChain;

    // Dynamic behaviour.
    f32 weight = 1.0f;
    f32 twist = 0.0f;
    f32 max_angle = 0.0f; // radians; <= 0 disables the clamp
    bool allow_stretch = false;
    f32 stretch_min = 0.75f;
    f32 stretch_max = 1.25f;

    // Two-bone / aim / look-at targets.
    Vec3 target{};
    Vec3 pole{};
    Vec3 axis{1.0f, 0.0f, 0.0f};

    // Foot op.
    u8 foot_index = 0;
    Vec3 foot_offset{};
    Vec3 foot_up_axis{0.0f, 1.0f, 0.0f};
    f32 normal_alpha = 1.0f;
    f32 pelvis_max_drop = 0.0f;
    u32 pelvis_name = 0;
    BoneIndex pelvis = kInvalidBone;

    // Constraint ops.
    u32 source_name = 0;
    u32 target_name = 0;
    BoneIndex source = kInvalidBone;
    BoneIndex destination = kInvalidBone;
    RigAxisFilter translation_filter = RigAxisFilter::All;
    RigAxisFilter rotation_filter = RigAxisFilter::All;
    RigAxisFilter scale_filter = RigAxisFilter::All;
    Transform copy_offset{};

    // Look-at distribution across the chain. Missing entries are equal weight.
    std::array<f32, kRigMaxChainBones> distribution{1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
};

// Immutable, baked rig description. Authoring is name-based; finalize() resolves
// every name to a BoneIndex, validates hierarchy and chain lengths, and records
// a skeleton fingerprint so a mismatched skeleton fails at bind, never per frame.
class RigAsset {
public:
    u16 add_chain(std::string_view name, std::span<const std::string_view> bone_names);

    u16 add_two_bone(u16 chain, const Vec3& target, const Vec3& pole, f32 twist = 0.0f,
                     bool allow_stretch = false, f32 stretch_max = 1.25f, f32 weight = 1.0f);
    u16 add_foot(u16 chain, u8 foot_index, const Vec3& foot_offset, const Vec3& foot_up_axis,
                 f32 normal_alpha, std::string_view pelvis_bone = {}, f32 pelvis_max_drop = 0.0f,
                 f32 weight = 1.0f);
    u16 add_look_at(u16 chain, const Vec3& target, const Vec3& axis, f32 max_angle,
                    std::span<const f32> distribution = {}, f32 weight = 1.0f);
    u16 add_parent(std::string_view source, std::string_view destination,
                   RigAxisFilter translation_filter = RigAxisFilter::All,
                   RigAxisFilter rotation_filter = RigAxisFilter::All,
                   RigAxisFilter scale_filter = RigAxisFilter::All, f32 weight = 1.0f);
    u16 add_aim(std::string_view bone, const Vec3& target, const Vec3& axis, f32 max_angle = 0.0f,
                f32 twist = 0.0f, f32 weight = 1.0f);
    u16 add_transform(std::string_view source, std::string_view destination, const Transform& offset,
                      RigAxisFilter translation_filter = RigAxisFilter::All,
                      RigAxisFilter rotation_filter = RigAxisFilter::All,
                      RigAxisFilter scale_filter = RigAxisFilter::All, f32 weight = 1.0f);

    [[nodiscard]] bool finalize(const Skeleton& skeleton);
    [[nodiscard]] bool finalized() const noexcept { return finalized_; }
    [[nodiscard]] bool compatible(const Skeleton& skeleton) const noexcept;
    [[nodiscard]] u32 skeleton_fingerprint() const noexcept { return skeleton_hash_; }

    [[nodiscard]] const std::vector<RigChain>& chains() const noexcept { return chains_; }
    [[nodiscard]] const std::vector<RigOp>& ops() const noexcept { return ops_; }
    [[nodiscard]] const RigChain* find_chain(std::string_view name) const;
    [[nodiscard]] u16 chain_index(std::string_view name) const;

private:
    struct ChainDesc {
        std::string name;
        std::vector<u32> bone_names;
    };

    void invalidate() noexcept { finalized_ = false; }

    std::vector<ChainDesc> chain_descs_;
    std::vector<RigChain> chains_;
    std::vector<RigOp> ops_;
    u32 skeleton_hash_ = 0;
    bool finalized_ = false;
};

// Computes a stable fingerprint over bone count, parent order, and name hashes.
[[nodiscard]] u32 rig_skeleton_fingerprint(const Skeleton& skeleton);

// Local-space accessor: the pose entry for one bone.
[[nodiscard]] Transform rig_local_transform(const Pose& pose, BoneIndex bone);
// Model-space accessors compose the parent chain on demand. They intentionally
// do not cache, so callers may mutate local transforms between calls.
[[nodiscard]] Mat4 rig_global_matrix(const Pose& pose, const Skeleton& skeleton, BoneIndex bone);
[[nodiscard]] Vec3 rig_global_position(const Pose& pose, const Skeleton& skeleton, BoneIndex bone);

// Ground query used by Foot ops. `foot_position` is the animated model-space
// foot origin. The callback writes a model-space point and upward normal and
// returns false when no ground was found. No physics or scene dependency is
// allowed in this module; the caller owns the query and can implement one fixed
// step of latency by using its previous-step pose.
using RigGroundQuery = bool (*)(void* user, const Vec3& foot_position, u8 foot_index, Vec3& out_point,
                                Vec3& out_normal);

// Runtime evaluator. bind() captures constraint offsets and allocates all
// scratch; apply() is allocation-free and deterministic for a fixed input pose.
class ControlRig {
public:
    bool bind(const RigAsset* asset, const Skeleton* skeleton);
    void unbind();
    [[nodiscard]] bool bound() const noexcept { return asset_ != nullptr && skeleton_ != nullptr; }
    [[nodiscard]] const RigAsset* asset() const noexcept { return asset_; }
    [[nodiscard]] const Skeleton* skeleton() const noexcept { return skeleton_; }

    void set_ground_query(RigGroundQuery query, void* user) noexcept;
    void set_target(u16 op, const Vec3& target);
    void clear_target(u16 op);
    void set_weight(u16 op, f32 weight);
    void set_enabled(u16 op, bool enabled);
    [[nodiscard]] bool enabled(u16 op) const;
    [[nodiscard]] f32 weight(u16 op) const;
    [[nodiscard]] bool has_target(u16 op) const;

    // Applies constraints, two-bone IK, foot IK, and look-at in op declaration
    // order. `dt` is the fixed step; this implementation is stateless per frame
    // so the same pose and dt always produce the same output. Returns true when
    // at least one op with non-zero weight ran.
    bool apply(Pose& pose, f32 dt);

    void reset();

private:
    struct OpState {
        bool enabled = true;
        f32 weight = 1.0f;
        bool has_target = false;
        Vec3 target{};
        bool has_offset = false;
        Transform offset{};
    };

    struct FootSample {
        bool hit = false;
        Vec3 point{};
        Vec3 normal{0.0f, 1.0f, 0.0f};
    };

    [[nodiscard]] bool prepare_feet(Pose& pose);
    [[nodiscard]] bool apply_two_bone(Pose& pose, const RigOp& op, f32 weight, const Vec3* override_target);
    [[nodiscard]] bool apply_foot(Pose& pose, const RigOp& op, const FootSample& sample, f32 weight);
    [[nodiscard]] bool apply_look_at(Pose& pose, const RigOp& op, f32 weight);
    [[nodiscard]] bool apply_aim(Pose& pose, const RigOp& op, f32 weight);
    [[nodiscard]] bool apply_constraint(Pose& pose, const RigOp& op, const OpState& state, f32 weight,
                                        bool parent_mode);

    const RigAsset* asset_ = nullptr;
    const Skeleton* skeleton_ = nullptr;
    RigGroundQuery ground_query_ = nullptr;
    void* ground_user_ = nullptr;

    std::vector<OpState> states_;
    std::vector<FootSample> foot_samples_;
    bool feet_prepared_ = false;
    bool pelvis_adjusted_ = false;
};

} // namespace whale::anim
