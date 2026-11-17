#pragma once

#include "whale/animation/Skeleton.h"
#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"
#include "whale/physics/PhysicsTypes.h"

#include <span>

namespace whale::ragdoll {

// One rigid body per skeleton bone. The body origin is the bone joint (the
// model-space bone origin at bind time), and the collision shape is offset and
// rotated in body space to span the bone segment. Keeping the body origin on
// the joint makes pose extraction and parent/child pivots exact.
struct RagdollPart {
    bool enabled = false;
    anim::BoneIndex bone = anim::kInvalidBone;

    physics::ShapeDesc shape{};
    physics::Layer layer = physics::Layer::Dynamic;

    f32 mass = 1.0f;
    f32 friction = 0.6f;
    f32 restitution = 0.0f;
    f32 linear_damping = 0.05f;
    f32 angular_damping = 0.4f;

    // Bind-pose model-space transform, used to place bodies and joints.
    Vec3 bind_position{};
    Quat bind_rotation = Quat::identity();
};

// A swing-twist joint from `parent` to `bone`. Root bones have enabled=false.
// Limits are radians. `collide_connected=false` uses the engine's shared
// collision-subgroup filter to skip parent/child contacts.
struct RagdollJoint {
    bool enabled = false;
    anim::BoneIndex bone = anim::kInvalidBone;
    anim::BoneIndex parent = anim::kInvalidBone;

    f32 twist_min = 0.0f;
    f32 twist_max = 0.0f;
    f32 swing_normal = 0.0f;
    f32 swing_plane = 0.0f;
    f32 max_friction_torque = 0.0f;
    bool collide_connected = false;
};

// Built profile. `parts` and `joints` are indexed by skeleton bone (parent
// first), so `parts[i].bone == i` for every entry. Disabled entries describe
// bones that intentionally have no body (fingers, twist bones, ...).
struct RagdollProfile {
    Array<RagdollPart> parts;
    Array<RagdollJoint> joints;

    [[nodiscard]] bool valid() const noexcept { return !parts.empty() && parts.size() == joints.size(); }
    [[nodiscard]] u32 body_count() const noexcept {
        u32 count = 0;
        for (const RagdollPart& part : parts) {
            count += part.enabled ? 1u : 0u;
        }
        return count;
    }
    [[nodiscard]] u32 joint_count() const noexcept {
        u32 count = 0;
        for (const RagdollJoint& joint : joints) {
            count += joint.enabled ? 1u : 0u;
        }
        return count;
    }
};

// Skeleton -> body/joint generator. Masses are volume-proportional and
// normalized to `total_mass`; the optional ratio stabilization mirrors Jolt
// RagdollSettings::Stabilize() by keeping parent/child mass ratios inside
// [min_mass_ratio, max_mass_ratio] without changing the total mass.
struct RagdollBuildConfig {
    f32 total_mass = 80.0f;

    f32 min_radius = 0.03f;
    f32 max_radius = 0.16f;
    f32 radius_fraction = 0.24f;
    f32 min_segment_length = 0.08f;
    f32 max_segment_length = 1.0f;
    f32 fallback_segment_length = 0.2f;

    // Per-bone minimum share of total mass. A small floor keeps leaf bones
    // responsive instead of producing near-zero masses.
    f32 min_mass_fraction = 0.02f;

    bool stabilize_mass_ratios = true;
    f32 min_mass_ratio = 0.8f;
    f32 max_mass_ratio = 1.2f;

    // Default joint limits in radians: 40 degrees of twist and 60 degrees of
    // swing in both planes.
    f32 default_twist_limit = 0.6981317008f;
    f32 default_swing_limit = 1.0471975512f;

    physics::Layer layer = physics::Layer::Dynamic;

    // Optional per-bone products. Empty means "every bone gets a body" and
    // "default limits for every joint". A mask entry of 0 disables that bone;
    // nonzero enables it. The root is still forced on so the profile always
    // has a valid root chain.
    std::span<const u8> bone_mask{};
    // Indexed by bone. Only entries with enabled=true replace the defaults.
    std::span<const RagdollJoint> joint_overrides{};
};

// Requires a built, non-empty skeleton. Returns an empty profile otherwise.
[[nodiscard]] RagdollProfile build_profile(const anim::Skeleton& skeleton,
                                           const RagdollBuildConfig& config = {});

// Rotates `from` onto `to`. Both inputs are normalized by the caller; the
// function is robust for antiparallel vectors.
[[nodiscard]] Quat rotation_from_to(const Vec3& from, const Vec3& to);

} // namespace whale::ragdoll
