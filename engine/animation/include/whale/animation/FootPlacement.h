#pragma once

#include "whale/animation/FootGround.h"
#include "whale/animation/Ik.h"
#include "whale/animation/Pose.h"
#include "whale/animation/Skeleton.h"
#include "whale/math/Vec.h"

namespace whale::anim {

// Name-based leg binding. Zero hashes use the conventional names below. A
// missing or non-contiguous leg disables that leg without failing the rig; a
// missing pelvis only disables pelvis compensation.
struct FootPlacementRig {
    u32 pelvis_name = 0;
    u32 left_thigh_name = 0;
    u32 left_calf_name = 0;
    u32 left_foot_name = 0;
    u32 right_thigh_name = 0;
    u32 right_calf_name = 0;
    u32 right_foot_name = 0;

    Vec3 left_foot_up_axis{0.0f, 1.0f, 0.0f};
    Vec3 right_foot_up_axis{0.0f, 1.0f, 0.0f};
};

struct FootPlacementSettings {
    // Foot origin height above the sampled ground point, along model Y.
    f32 sole_height = 0.05f;
    // Bounded vertical correction from the animated foot. A step higher than
    // max_step_up is clipped; a step lower than max_step_down is clipped.
    f32 max_step_up = 0.35f;
    f32 max_step_down = 0.35f;
    // Euclidean bound on the whole leg-target correction. Zero disables it.
    f32 max_target_offset = 0.55f;
    // Bounded pelvis translation applied before the leg solves. `rise` stays
    // zero by default: a character only sinks to reach low ground.
    f32 pelvis_max_drop = 0.30f;
    f32 pelvis_max_rise = 0.0f;
    // Maximum pelvis tilt toward the average ground normal, in degrees. Zero
    // keeps the pelvis upright; the tilt never exceeds the setting. The tilt
    // rotates the whole body, so a foot that missed the ground follows the
    // tilted pelvis instead of keeping its animated world position.
    f32 pelvis_max_tilt_degrees = 0.0f;
    f32 normal_alpha = 1.0f;
    f32 alpha = 1.0f;
    bool compensate_pelvis = true;
};

struct FootPlacementReport {
    Pose pose;
    bool finite = true;
    bool left_hit = false;
    bool right_hit = false;
    bool left_solved = false;
    bool right_solved = false;
    f32 left_offset = 0.0f;
    f32 right_offset = 0.0f;
    f32 pelvis_drop = 0.0f;
    f32 pelvis_tilt_degrees = 0.0f;
    u32 solved_feet = 0;
};

// Deterministic foot placement over the existing two-bone/foot IK. solve()
// copies the input pose once and returns a new pose; the input is const. Fixed
// order: clamp both targets, compute one bounded pelvis correction for both
// legs, then solve left before right.
class FootPlacement {
public:
    bool bind(const Skeleton& skeleton, const FootPlacementRig& rig = {});
    void unbind();
    [[nodiscard]] bool bound() const noexcept { return skeleton_ != nullptr; }
    [[nodiscard]] const Skeleton* skeleton() const noexcept { return skeleton_; }
    [[nodiscard]] bool has_left_leg() const noexcept { return left_valid_; }
    [[nodiscard]] bool has_right_leg() const noexcept { return right_valid_; }
    [[nodiscard]] bool has_pelvis() const noexcept { return pelvis_ != kInvalidBone; }
    [[nodiscard]] BoneIndex left_foot_bone() const noexcept { return left_.foot; }
    [[nodiscard]] BoneIndex right_foot_bone() const noexcept { return right_.foot; }

    [[nodiscard]] FootPlacementReport solve(const Pose& input, const FootGroundSample& left,
                                            const FootGroundSample& right,
                                            const FootPlacementSettings& settings = {}) const;

private:
    struct Leg {
        BoneIndex thigh = kInvalidBone;
        BoneIndex calf = kInvalidBone;
        BoneIndex foot = kInvalidBone;
        Vec3 up_axis{0.0f, 1.0f, 0.0f};
    };

    const Skeleton* skeleton_ = nullptr;
    BoneIndex pelvis_ = kInvalidBone;
    Leg left_{};
    Leg right_{};
    bool left_valid_ = false;
    bool right_valid_ = false;
};

// Plant phase of one foot.
enum class FootPlantPhase : u8 {
    Unplanted = 0, // the foot follows the sampled ground
    Planted,       // the foot is locked to a ground point
    Replanted,     // the lock moved to a new ground point this frame
};

// Per-foot plant state. `age` counts the seconds the lock has been held and
// `speed` is the animated foot speed in model units per second.
struct FootPlantState {
    FootPlantPhase phase = FootPlantPhase::Unplanted;
    bool locked = false;
    Vec3 point{};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    f32 age = 0.0f;
    f32 speed = 0.0f;
};

// Result of one tracker update: the effective ground samples and the plant
// state that produced them. `traced_feet` counts the feet whose trace
// returned a usable hit, `planted_feet` the feet that hold a lock.
struct FootPlantResult {
    FootGroundSample left{};
    FootGroundSample right{};
    FootPlantState left_state{};
    FootPlantState right_state{};
    u32 planted_feet = 0;
    u32 traced_feet = 0;
};

// Tuning for the plant tracker.
struct FootPlantSettings {
    // A foot slower than this can plant.
    f32 plant_speed = 0.35f;
    // A foot can only plant when the sampled ground is at most this far below
    // the animated foot, so a swing or a fall does not plant.
    f32 plant_height = 0.25f;
    // The lock releases when the animated foot rises this far above the
    // locked point.
    f32 release_height = 0.20f;
    // The lock releases when the animated foot drifts this far from the locked
    // point: the leg can no longer reach it.
    f32 release_distance = 0.60f;
    // The lock moves to a new ground point when the sampled ground moves this
    // far from the locked point.
    f32 replant_distance = 0.25f;
    // Hard lock timeout in seconds.
    f32 max_lock_time = 1.50f;
    bool enable = true;
};

// Temporal foot locking. The tracker traces the ground under both feet, keeps
// a model-space lock while a foot is planted and releases it when the foot
// lifts, drifts out of reach or the lock times out. The effective samples are
// handed to FootPlacement::solve(), so the placement itself stays stateless.
//
// The tracker never invents ground: a trace miss keeps the animated foot.
class FootPlantTracker {
public:
    void reset() noexcept;

    // Traces both feet, updates the lock state and returns the effective
    // samples. `delta_seconds` is clamped to [0, 0.25]. An unbound placement,
    // a non-finite pose or an invalid query leaves the state untouched.
    [[nodiscard]] FootPlantResult update(const FootPlacement& placement, const Pose& input,
                                         const FootGroundQuery& query, f32 delta_seconds,
                                         const FootPlantSettings& settings = {});

    [[nodiscard]] const FootPlantState& left_state() const noexcept { return left_.state; }
    [[nodiscard]] const FootPlantState& right_state() const noexcept { return right_.state; }

private:
    struct Foot {
        FootPlantState state{};
        Vec3 last_animated{};
        bool has_last_animated = false;
        // A released lock needs a fresh contact: the foot follows the sampled
        // ground for one frame before it can plant again.
        bool released = false;
        // Height of the animated foot above the locked point at plant time.
        // The lift release is measured relative to it, so a rig with a tall
        // ankle does not release its lock every frame.
        f32 plant_height_offset = 0.0f;
    };

    Foot left_{};
    Foot right_{};
};

} // namespace whale::anim
