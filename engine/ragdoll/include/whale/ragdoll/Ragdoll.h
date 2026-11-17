#pragma once

#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"
#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/physics/PhysicsWorld.h"
#include "whale/ragdoll/RagdollProfile.h"

namespace whale::ragdoll {

enum class RagdollMode : u8 {
    Animated = 0,
    Physics = 1,
    Recovering = 2,
};

struct RagdollOptions {
    // Automatic sleep. Thresholds are max body speeds in m/s and rad/s; the
    // delay is accumulated in fixed steps. Set auto_sleep=false to rely on
    // Jolt's own sleep timer.
    bool auto_sleep = true;
    f32 linear_sleep_threshold = 0.08f;
    f32 angular_sleep_threshold = 0.20f;
    f32 sleep_delay = 0.75f;

    // Blend duration from the ragdoll snapshot back to animation. 0 switches
    // to animation immediately.
    f32 recovery_duration = 0.5f;
};

// A world-space hit. `point` should be the surface point in model space (the
// same space the skeleton lives in). The impulse is distributed over bodies
// with an inverse-square distance falloff; `bone` guarantees that bone gets a
// full-strength kick even when the point is a little off.
struct HitReaction {
    Vec3 point{};
    Vec3 impulse{};
    f32 radius = 0.35f;
    f32 minimum_weight = 0.02f;
    anim::BoneIndex bone = anim::kInvalidBone;
};

struct HitResult {
    u32 body_count = 0;
    f32 total_impulse = 0.0f;
};

// Skeleton-driven ragdoll on top of PhysicsWorld.
//
// Lifecycle:
//  - create() queues one kinematic body per enabled bone and one swing-twist
//    joint per non-root body. The joints appear on the next world flush.
//  - enter_physics(pose) switches the bodies to dynamic, places them at the
//    supplied pose, zeroes velocities and activates them.
//  - update(dt, animation_pose) advances auto-sleep or the recovery blend and
//    keeps kinematic bodies following animation outside Physics mode.
//  - apply_to_pose(animation_pose, out) produces the render pose. In Physics
//    mode it is the body pose, in Recovering it is a smooth blend, and in
//    Animated mode it is exactly the animation pose.
//
// Determinism: bodies are created in bone order with user data `base + bone`,
// joints in bone order with `base + body_count + bone`, impulses are applied
// in bone order, and no random or wall-clock state is used. The PhysicsWorld
// single-worker configuration is the deterministic test path.
//
// Lifetime: the PhysicsWorld must outlive the Ragdoll. destroy() releases the
// handles early; the destructor calls it when the world is still alive.
class Ragdoll {
public:
    Ragdoll() = default;
    ~Ragdoll();

    Ragdoll(const Ragdoll&) = delete;
    Ragdoll& operator=(const Ragdoll&) = delete;
    Ragdoll(Ragdoll&&) = delete;
    Ragdoll& operator=(Ragdoll&&) = delete;

    // Returns false for an empty/invalid profile or when a body cannot be
    // created. A failed create leaves no handles behind.
    [[nodiscard]] bool create(physics::PhysicsWorld& world, const anim::Skeleton& skeleton,
                              const RagdollProfile& profile, const RagdollOptions& options = {},
                              u64 user_data_base = 0);
    void destroy();

    [[nodiscard]] bool valid() const noexcept { return world_ != nullptr && mapped_count_ > 0; }
    [[nodiscard]] const RagdollProfile& profile() const noexcept { return profile_; }
    [[nodiscard]] const RagdollOptions& options() const noexcept { return options_; }
    [[nodiscard]] const anim::Skeleton* skeleton() const noexcept { return skeleton_; }
    [[nodiscard]] u64 user_data_base() const noexcept { return user_data_base_; }

    [[nodiscard]] RagdollMode mode() const noexcept { return mode_; }
    [[nodiscard]] f32 ragdoll_weight() const noexcept;
    [[nodiscard]] f32 animation_weight() const noexcept;

    [[nodiscard]] u32 body_count() const noexcept { return mapped_count_; }
    [[nodiscard]] u32 joint_count() const noexcept { return joint_count_; }
    [[nodiscard]] physics::BodyHandle body(anim::BoneIndex bone) const noexcept;
    [[nodiscard]] physics::JointHandle joint(anim::BoneIndex bone) const noexcept;
    [[nodiscard]] physics::JointState joint_state(anim::BoneIndex bone) const;

    // Fills `out` with body transforms converted back to local bone space.
    // Unmapped bones receive the bind pose. Returns false when there is no
    // world/skeleton.
    [[nodiscard]] bool read_pose(anim::Pose& out) const;

    // Teleports bodies to the model-space pose. Does not change motion type.
    void set_pose(const anim::Pose& pose);

    // Starts the simulation from `current_pose` (usually the current animated
    // or blended output). Bodies become dynamic and are activated.
    void enter_physics(const anim::Pose& current_pose);

    // Captures the current ragdoll pose and starts blending it back to
    // `animation_pose`. Bodies become kinematic and follow the blend.
    void begin_recovery(const anim::Pose& animation_pose);

    // Fixed-step update. Call after PhysicsWorld::step()/update().
    void update(f32 fixed_dt, const anim::Pose& animation_pose);

    // Render pose. Safe in every mode; does not mutate the ragdoll.
    void apply_to_pose(const anim::Pose& animation_pose, anim::Pose& out) const;

    // Switches to Physics mode if needed, wakes every body, and applies the
    // impulse with distance falloff. Pass the pose that is currently rendered
    // so a hit during animation starts from the visible pose.
    [[nodiscard]] HitResult apply_hit(const HitReaction& hit, const anim::Pose& current_pose);

    void wake();
    void sleep();
    // True when no rigid-body simulation is active: Animated and Recovering
    // report true, as does a Physics ragdoll after sleep() or the auto-sleep
    // timer expires.
    [[nodiscard]] bool is_sleeping() const;

private:
    struct GlobalPose {
        Array<Vec3> position;
        Array<Quat> rotation;
        Array<Vec3> scale;
    };

    [[nodiscard]] bool compose_globals(const anim::Pose& pose, GlobalPose& out) const;
    void build_ragdoll_pose(const anim::Pose& fallback, anim::Pose& out) const;
    void sync_bodies(const anim::Pose& pose, f32 fixed_dt);
    void set_motion(physics::MotionType motion);

    physics::PhysicsWorld* world_ = nullptr;
    const anim::Skeleton* skeleton_ = nullptr;
    RagdollProfile profile_{};
    RagdollOptions options_{};
    u64 user_data_base_ = 0;

    Array<physics::BodyHandle> bodies_;
    Array<physics::JointHandle> joints_;
    u32 mapped_count_ = 0;
    u32 joint_count_ = 0;

    RagdollMode mode_ = RagdollMode::Animated;
    bool asleep_ = false;
    f32 rest_time_ = 0.0f;
    f32 recovery_time_ = 0.0f;
    anim::Pose recovery_snapshot_;
};

} // namespace whale::ragdoll
