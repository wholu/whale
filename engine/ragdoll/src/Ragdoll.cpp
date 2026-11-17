#include "whale/ragdoll/Ragdoll.h"

#include "whale/core/Log.h"
#include "whale/math/Math.h"

#include <algorithm>
#include <cmath>

namespace whale::ragdoll {
namespace {

[[nodiscard]] Vec3 safe_normalize(const Vec3& value, const Vec3& fallback) {
    const f32 squared = length_squared(value);
    if (squared <= 1.0e-12f) {
        return fallback;
    }
    return value / std::sqrt(squared);
}

[[nodiscard]] bool finite_vec(const Vec3& value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

[[nodiscard]] f32 smoothstep(f32 t) {
    const f32 clamped = clamp(t, 0.0f, 1.0f);
    return clamped * clamped * (3.0f - 2.0f * clamped);
}

} // namespace

Ragdoll::~Ragdoll() {
    destroy();
}

void Ragdoll::destroy() {
    if (world_ != nullptr) {
        for (const physics::JointHandle handle : joints_) {
            if (handle.valid()) {
                world_->destroy_joint(handle);
            }
        }
        for (const physics::BodyHandle handle : bodies_) {
            if (handle.valid()) {
                world_->destroy_body(handle);
            }
        }
    }
    bodies_.clear();
    joints_.clear();
    mapped_count_ = 0;
    joint_count_ = 0;
    world_ = nullptr;
    skeleton_ = nullptr;
    mode_ = RagdollMode::Animated;
    asleep_ = false;
    rest_time_ = 0.0f;
    recovery_time_ = 0.0f;
    recovery_snapshot_ = anim::Pose{};
}

bool Ragdoll::create(physics::PhysicsWorld& world, const anim::Skeleton& skeleton,
                     const RagdollProfile& profile, const RagdollOptions& options, u64 user_data_base) {
    destroy();

    if (!profile.valid() || skeleton.empty() || profile.parts.size() != skeleton.bone_count()) {
        return false;
    }
    for (usize index = 0; index < profile.parts.size(); ++index) {
        if (profile.parts[index].bone != static_cast<anim::BoneIndex>(index)) {
            return false;
        }
    }
    if (!profile.parts[0].enabled) {
        return false;
    }

    world_ = &world;
    skeleton_ = &skeleton;
    profile_ = profile;
    options_ = options;
    user_data_base_ = user_data_base;

    const usize bone_count = profile_.parts.size();
    bodies_.resize(bone_count);
    joints_.resize(bone_count);
    for (usize index = 0; index < bone_count; ++index) {
        bodies_[index] = physics::kInvalidBody;
        joints_[index] = physics::kInvalidJoint;
    }

    // Bodies first, in bone order. Kinematic is the animated/rest state; the
    // deferred creation path lets the caller finish configuration before the
    // first step.
    for (usize index = 0; index < bone_count; ++index) {
        const RagdollPart& part = profile_.parts[index];
        if (!part.enabled) {
            continue;
        }
        physics::BodyDesc desc;
        desc.shape = part.shape;
        desc.motion = physics::MotionType::Kinematic;
        desc.layer = part.layer;
        desc.position = part.bind_position;
        desc.rotation = part.bind_rotation;
        desc.user_data = user_data_base_ + static_cast<u64>(index);
        desc.mass = part.mass;
        desc.friction = part.friction;
        desc.restitution = part.restitution;
        desc.linear_damping = part.linear_damping;
        desc.angular_damping = part.angular_damping;
        desc.allow_sleep = true;
        desc.allow_motion_change = true;
        desc.ccd = false;

        bodies_[index] = world_->create_body(desc);
        if (!bodies_[index].valid()) {
            WHALE_LOG_ERROR("ragdoll", "failed to create body for bone {}", index);
            destroy();
            return false;
        }
        ++mapped_count_;
    }

    // Joints second, also in bone order. Each non-root body swings and twists
    // relative to its nearest enabled ancestor.
    for (usize index = 0; index < bone_count; ++index) {
        const RagdollJoint& joint = profile_.joints[index];
        if (!joint.enabled) {
            continue;
        }
        const anim::BoneIndex parent = joint.parent;
        if (parent == anim::kInvalidBone || parent >= bone_count || !bodies_[parent].valid() ||
            !bodies_[index].valid()) {
            WHALE_LOG_ERROR("ragdoll", "joint for bone {} has no parent body", index);
            destroy();
            return false;
        }

        const RagdollPart& parent_part = profile_.parts[parent];
        const RagdollPart& child_part = profile_.parts[index];

        Vec3 twist_world = child_part.bind_position - parent_part.bind_position;
        if (length_squared(twist_world) <= 1.0e-12f) {
            Vec3 local_direction = safe_normalize(child_part.shape.offset, Vec3::unit_y());
            twist_world = child_part.bind_rotation.rotate(local_direction);
        }
        twist_world = safe_normalize(twist_world, Vec3::unit_y());

        Vec3 plane_world = Vec3::unit_y();
        if (std::fabs(dot(plane_world, twist_world)) > 0.9f) {
            plane_world = Vec3::unit_x();
            if (std::fabs(dot(plane_world, twist_world)) > 0.9f) {
                plane_world = Vec3::unit_z();
            }
        }
        plane_world = plane_world - twist_world * dot(plane_world, twist_world);
        plane_world = safe_normalize(plane_world, Vec3::unit_z());

        physics::JointDesc desc;
        desc.type = physics::JointType::SwingTwist;
        desc.body_a = bodies_[parent];
        desc.body_b = bodies_[index];
        desc.pivot_a = parent_part.bind_rotation.conjugate().rotate(child_part.bind_position -
                                                                    parent_part.bind_position);
        desc.pivot_b = Vec3::zero();
        desc.axis_a = parent_part.bind_rotation.conjugate().rotate(twist_world);
        desc.axis_b = child_part.bind_rotation.conjugate().rotate(twist_world);
        desc.normal_a = parent_part.bind_rotation.conjugate().rotate(plane_world);
        desc.normal_b = child_part.bind_rotation.conjugate().rotate(plane_world);
        desc.limits = true;
        desc.swing_normal_half_angle = joint.swing_normal;
        desc.swing_plane_half_angle = joint.swing_plane;
        desc.twist_min = joint.twist_min;
        desc.twist_max = joint.twist_max;
        desc.max_friction_torque = joint.max_friction_torque;
        desc.collide_connected = joint.collide_connected;
        desc.user_data = user_data_base_ + static_cast<u64>(mapped_count_) + static_cast<u64>(index);

        joints_[index] = world_->create_joint(desc);
        if (!joints_[index].valid()) {
            WHALE_LOG_ERROR("ragdoll", "failed to create joint for bone {}", index);
            destroy();
            return false;
        }
        ++joint_count_;
    }

    mode_ = RagdollMode::Animated;
    asleep_ = false;
    rest_time_ = 0.0f;
    recovery_time_ = 0.0f;
    return true;
}

physics::BodyHandle Ragdoll::body(anim::BoneIndex bone) const noexcept {
    if (bone >= bodies_.size()) {
        return physics::kInvalidBody;
    }
    return bodies_[bone];
}

physics::JointHandle Ragdoll::joint(anim::BoneIndex bone) const noexcept {
    if (bone >= joints_.size()) {
        return physics::kInvalidJoint;
    }
    return joints_[bone];
}

physics::JointState Ragdoll::joint_state(anim::BoneIndex bone) const {
    const physics::JointHandle handle = joint(bone);
    if (world_ == nullptr || !handle.valid()) {
        return {};
    }
    return world_->get_joint_state(handle);
}

f32 Ragdoll::ragdoll_weight() const noexcept {
    switch (mode_) {
    case RagdollMode::Animated:
        return 0.0f;
    case RagdollMode::Physics:
        return 1.0f;
    case RagdollMode::Recovering: {
        const f32 duration = options_.recovery_duration;
        if (duration <= 1.0e-6f) {
            return 0.0f;
        }
        return 1.0f - smoothstep(recovery_time_ / duration);
    }
    }
    return 0.0f;
}

f32 Ragdoll::animation_weight() const noexcept {
    return 1.0f - ragdoll_weight();
}

bool Ragdoll::compose_globals(const anim::Pose& pose, GlobalPose& out) const {
    if (skeleton_ == nullptr) {
        return false;
    }
    const usize bone_count = skeleton_->bone_count();
    if (pose.local.size() < bone_count) {
        return false;
    }
    out.position.resize(bone_count);
    out.rotation.resize(bone_count);
    out.scale.resize(bone_count);

    for (usize index = 0; index < bone_count; ++index) {
        const Transform& local = pose.local[index];
        const anim::BoneIndex parent = skeleton_->bones[index].parent;
        if (parent == anim::kInvalidBone) {
            out.position[index] = local.position;
            out.rotation[index] = local.rotation.normalized();
            out.scale[index] = local.scale;
            continue;
        }
        out.position[index] =
            out.position[parent] + out.rotation[parent].rotate(out.scale[parent] * local.position);
        out.rotation[index] = (out.rotation[parent] * local.rotation).normalized();
        out.scale[index] = out.scale[parent] * local.scale;
    }
    return true;
}

void Ragdoll::build_ragdoll_pose(const anim::Pose& fallback, anim::Pose& out) const {
    if (skeleton_ == nullptr || world_ == nullptr) {
        out = fallback;
        return;
    }
    const usize bone_count = skeleton_->bone_count();
    if (fallback.local.size() < bone_count) {
        out = fallback;
        return;
    }

    out = fallback;
    GlobalPose current;
    current.position.resize(bone_count);
    current.rotation.resize(bone_count);
    current.scale.resize(bone_count);

    for (usize index = 0; index < bone_count; ++index) {
        const physics::BodyHandle handle = bodies_[index];
        const Transform& fallback_local = fallback.local[index];
        const anim::BoneIndex parent = skeleton_->bones[index].parent;

        if (!handle.valid()) {
            if (parent == anim::kInvalidBone) {
                current.position[index] = fallback_local.position;
                current.rotation[index] = fallback_local.rotation.normalized();
                current.scale[index] = fallback_local.scale;
            } else {
                current.position[index] =
                    current.position[parent] +
                    current.rotation[parent].rotate(current.scale[parent] * fallback_local.position);
                current.rotation[index] = (current.rotation[parent] * fallback_local.rotation).normalized();
                current.scale[index] = current.scale[parent] * fallback_local.scale;
            }
            continue;
        }

        const physics::BodyState state = world_->get_body_state(handle);
        current.position[index] = state.position;
        current.rotation[index] = state.rotation.normalized();
        current.scale[index] = parent == anim::kInvalidBone ? fallback_local.scale
                                                            : current.scale[parent] * fallback_local.scale;

        Transform local = fallback_local;
        if (parent == anim::kInvalidBone) {
            local.position = state.position;
            local.rotation = state.rotation.normalized();
        } else {
            const Quat inverse_parent = current.rotation[parent].conjugate();
            const Vec3 offset = state.position - current.position[parent];
            Vec3 scaled = inverse_parent.rotate(offset);
            if (std::fabs(current.scale[parent].x) > 1.0e-8f) {
                scaled.x /= current.scale[parent].x;
            }
            if (std::fabs(current.scale[parent].y) > 1.0e-8f) {
                scaled.y /= current.scale[parent].y;
            }
            if (std::fabs(current.scale[parent].z) > 1.0e-8f) {
                scaled.z /= current.scale[parent].z;
            }
            local.position = scaled;
            local.rotation = (inverse_parent * state.rotation).normalized();
        }
        out.local[index] = local;
    }
}

bool Ragdoll::read_pose(anim::Pose& out) const {
    if (skeleton_ == nullptr || world_ == nullptr) {
        return false;
    }
    anim::Pose bind;
    bind.reset_to_bind(*skeleton_);
    build_ragdoll_pose(bind, out);
    return true;
}

void Ragdoll::set_pose(const anim::Pose& pose) {
    if (!valid()) {
        return;
    }
    GlobalPose globals;
    if (!compose_globals(pose, globals)) {
        return;
    }
    const bool activate = mode_ == RagdollMode::Physics;
    for (usize index = 0; index < bodies_.size(); ++index) {
        const physics::BodyHandle handle = bodies_[index];
        if (!handle.valid()) {
            continue;
        }
        world_->set_body_position(handle, globals.position[index], globals.rotation[index], activate);
    }
}

void Ragdoll::enter_physics(const anim::Pose& current_pose) {
    if (!valid()) {
        return;
    }
    mode_ = RagdollMode::Physics;
    asleep_ = false;
    rest_time_ = 0.0f;
    recovery_time_ = 0.0f;
    set_motion(physics::MotionType::Dynamic);
    set_pose(current_pose);
    for (const physics::BodyHandle handle : bodies_) {
        if (!handle.valid()) {
            continue;
        }
        world_->set_body_linear_velocity(handle, Vec3::zero());
        world_->set_body_angular_velocity(handle, Vec3::zero());
    }
    wake();
}

void Ragdoll::begin_recovery(const anim::Pose& animation_pose) {
    if (!valid() || mode_ != RagdollMode::Physics) {
        return;
    }
    apply_to_pose(animation_pose, recovery_snapshot_);
    if (recovery_snapshot_.local.empty()) {
        // valid() guarantees a skeleton and world, so this cannot fail; the
        // empty check is only a fast path for callers that already filled the
        // snapshot from their animation pose.
        (void)read_pose(recovery_snapshot_);
    }
    mode_ = RagdollMode::Recovering;
    recovery_time_ = 0.0f;
    asleep_ = false;
    set_motion(physics::MotionType::Kinematic);
    set_pose(recovery_snapshot_);
}

void Ragdoll::update(f32 fixed_dt, const anim::Pose& animation_pose) {
    if (!valid()) {
        return;
    }
    const f32 dt = fixed_dt > 0.0f ? fixed_dt : 0.0f;

    switch (mode_) {
    case RagdollMode::Animated:
        sync_bodies(animation_pose, dt);
        return;
    case RagdollMode::Recovering: {
        recovery_time_ += dt;
        const f32 duration = options_.recovery_duration;
        if (duration <= 1.0e-6f || recovery_time_ >= duration) {
            recovery_time_ = duration > 0.0f ? duration : 0.0f;
            mode_ = RagdollMode::Animated;
            sync_bodies(animation_pose, dt);
            return;
        }
        anim::Pose blended;
        apply_to_pose(animation_pose, blended);
        sync_bodies(blended, dt);
        return;
    }
    case RagdollMode::Physics: {
        if (!options_.auto_sleep || asleep_) {
            return;
        }
        f32 max_linear = 0.0f;
        f32 max_angular = 0.0f;
        for (const physics::BodyHandle handle : bodies_) {
            if (!handle.valid()) {
                continue;
            }
            const physics::BodyState state = world_->get_body_state(handle);
            max_linear = std::max(max_linear, length(state.linear_velocity));
            max_angular = std::max(max_angular, length(state.angular_velocity));
        }
        if (max_linear <= options_.linear_sleep_threshold &&
            max_angular <= options_.angular_sleep_threshold) {
            rest_time_ += dt;
        } else {
            rest_time_ = 0.0f;
        }
        if (rest_time_ >= options_.sleep_delay) {
            sleep();
        }
        return;
    }
    }
}

void Ragdoll::apply_to_pose(const anim::Pose& animation_pose, anim::Pose& out) const {
    if (!valid() || mode_ == RagdollMode::Animated) {
        out = animation_pose;
        return;
    }

    const f32 weight = ragdoll_weight();
    if (mode_ == RagdollMode::Physics) {
        build_ragdoll_pose(animation_pose, out);
        return;
    }

    if (recovery_snapshot_.local.empty()) {
        out = animation_pose;
        return;
    }
    if (weight <= 0.0f) {
        out = animation_pose;
        return;
    }
    if (weight >= 1.0f) {
        out = recovery_snapshot_;
        return;
    }
    anim::blend_pose(animation_pose, recovery_snapshot_, weight, out);
}

HitResult Ragdoll::apply_hit(const HitReaction& hit, const anim::Pose& current_pose) {
    HitResult result;
    if (!valid() || !finite_vec(hit.point) || !finite_vec(hit.impulse)) {
        return result;
    }
    if (length_squared(hit.impulse) <= 1.0e-12f) {
        return result;
    }

    if (mode_ != RagdollMode::Physics) {
        enter_physics(current_pose);
    }
    wake();

    const f32 radius = std::max(hit.radius, 1.0e-3f);
    const f32 minimum_weight = clamp(hit.minimum_weight, 0.0f, 1.0f);
    for (usize index = 0; index < bodies_.size(); ++index) {
        const physics::BodyHandle handle = bodies_[index];
        if (!handle.valid()) {
            continue;
        }
        const physics::BodyState state = world_->get_body_state(handle);
        const f32 distance = length(state.position - hit.point);
        const f32 normalized = distance / radius;
        f32 weight = 1.0f / (1.0f + normalized * normalized);
        if (hit.bone != anim::kInvalidBone && hit.bone == static_cast<anim::BoneIndex>(index)) {
            weight = 1.0f;
        }
        if (weight < minimum_weight) {
            continue;
        }
        const Vec3 impulse = hit.impulse * weight;
        world_->add_impulse_at_point(handle, impulse, hit.point);
        ++result.body_count;
        result.total_impulse += length(impulse);
    }
    return result;
}

void Ragdoll::wake() {
    if (!valid()) {
        return;
    }
    asleep_ = false;
    rest_time_ = 0.0f;
    if (mode_ != RagdollMode::Physics) {
        return;
    }
    for (const physics::BodyHandle handle : bodies_) {
        if (handle.valid()) {
            world_->activate_body(handle);
        }
    }
}

void Ragdoll::sleep() {
    if (!valid() || mode_ != RagdollMode::Physics) {
        return;
    }
    for (const physics::BodyHandle handle : bodies_) {
        if (handle.valid()) {
            world_->deactivate_body(handle);
        }
    }
    asleep_ = true;
    rest_time_ = options_.sleep_delay;
}

bool Ragdoll::is_sleeping() const {
    if (!valid()) {
        return true;
    }
    if (mode_ != RagdollMode::Physics) {
        return true;
    }
    return asleep_;
}

void Ragdoll::sync_bodies(const anim::Pose& pose, f32 fixed_dt) {
    if (!valid()) {
        return;
    }
    GlobalPose globals;
    if (!compose_globals(pose, globals)) {
        return;
    }
    for (usize index = 0; index < bodies_.size(); ++index) {
        const physics::BodyHandle handle = bodies_[index];
        if (!handle.valid()) {
            continue;
        }
        world_->move_kinematic(handle, globals.position[index], globals.rotation[index], fixed_dt);
    }
}

void Ragdoll::set_motion(physics::MotionType motion) {
    if (!valid()) {
        return;
    }
    for (const physics::BodyHandle handle : bodies_) {
        if (handle.valid()) {
            world_->set_body_motion_type(handle, motion);
        }
    }
}

} // namespace whale::ragdoll
