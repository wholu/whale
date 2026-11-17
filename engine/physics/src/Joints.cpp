#include "PhysicsWorldImpl.h"

#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/BodyLockMulti.h>
#include <Jolt/Physics/Constraints/ConeConstraint.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <algorithm>
#include <cfloat>
#include <cmath>

namespace whale::physics {

namespace {

constexpr u32 kInvalidCollisionSubgroup = 0xFFFFFFFFu;
constexpr u32 kMaxCollisionSubgroups = 1024;

[[nodiscard]] Vec3 safe_normalize(const Vec3& value, const Vec3& fallback) {
    const f32 squared = length_squared(value);
    if (squared <= 1.0e-12f) {
        return fallback;
    }
    return value / std::sqrt(squared);
}

// Returns a unit axis perpendicular to `axis`.
[[nodiscard]] Vec3 orthonormal(const Vec3& axis, const Vec3& hint) {
    const Vec3 primary = safe_normalize(axis, Vec3::unit_x());
    Vec3 secondary = hint - primary * dot(hint, primary);
    if (length_squared(secondary) <= 1.0e-12f) {
        secondary = cross(primary, Vec3::unit_z());
        if (length_squared(secondary) <= 1.0e-12f) {
            secondary = cross(primary, Vec3::unit_y());
        }
    }
    return safe_normalize(secondary, Vec3::unit_y());
}

[[nodiscard]] Vec3 world_point(const JPH::Body& body, const Vec3& local) {
    return detail::from_jolt(body.GetPosition()) +
           detail::from_jolt(body.GetRotation() * detail::to_jolt(local));
}

[[nodiscard]] JPH::RVec3 to_r(const Vec3& value) {
    return detail::to_jolt_r(value);
}

[[nodiscard]] Vec3 world_direction(const JPH::Body& body, const Vec3& local) {
    return detail::from_jolt(body.GetRotation() * detail::to_jolt(local));
}

[[nodiscard]] JPH::EMotorState to_motor_state(JointMotorMode mode) {
    switch (mode) {
    case JointMotorMode::Off:
        return JPH::EMotorState::Off;
    case JointMotorMode::Velocity:
        return JPH::EMotorState::Velocity;
    case JointMotorMode::Position:
        return JPH::EMotorState::Position;
    case JointMotorMode::PositionAndVelocity:
        return JPH::EMotorState::PositionAndVelocity;
    }
    return JPH::EMotorState::Off;
}

void configure_motor(JPH::MotorSettings& target, const JointMotorSettings& source) {
    target.mSpringSettings.mMode = JPH::ESpringMode::FrequencyAndDamping;
    target.mSpringSettings.mFrequency = std::max(source.frequency, 0.0f);
    target.mSpringSettings.mDamping = std::max(source.damping, 0.0f);
    if (source.max_force > 0.0f) {
        target.SetForceLimit(source.max_force);
    }
    if (source.max_torque > 0.0f) {
        target.SetTorqueLimit(source.max_torque);
    }
}

struct BodyFrames {
    Vec3 point_a{};
    Vec3 point_b{};
    Vec3 axis_a{};
    Vec3 axis_b{};
    Vec3 normal_a{};
    Vec3 normal_b{};
};

[[nodiscard]] BodyFrames make_frames(const JointDesc& desc, const JPH::Body& body_a,
                                     const JPH::Body* body_b) {
    BodyFrames frames;
    frames.point_a = world_point(body_a, desc.pivot_a);
    frames.axis_a = safe_normalize(world_direction(body_a, desc.axis_a), Vec3::unit_x());
    frames.normal_a = orthonormal(frames.axis_a, world_direction(body_a, desc.normal_a));

    if (body_b != nullptr) {
        frames.point_b = world_point(*body_b, desc.pivot_b);
        frames.axis_b = safe_normalize(world_direction(*body_b, desc.axis_b), frames.axis_a);
        frames.normal_b = orthonormal(frames.axis_b, world_direction(*body_b, desc.normal_b));
    } else {
        // World anchor: the second half of the description is world space.
        frames.point_b = desc.pivot_b;
        frames.axis_b = safe_normalize(desc.axis_b, frames.axis_a);
        frames.normal_b = orthonormal(frames.axis_b, desc.normal_b);
    }
    return frames;
}

[[nodiscard]] f32 vec_length(const JPH::Vec3& value) {
    return std::sqrt(value.GetX() * value.GetX() + value.GetY() * value.GetY() + value.GetZ() * value.GetZ());
}

void ensure_collision_filter(PhysicsWorld::Impl& impl) {
    if (impl.collision_filter_initialized) {
        return;
    }
    impl.joint_collision_filter = new JPH::GroupFilterTable(kMaxCollisionSubgroups);
    impl.free_collision_subgroups.reserve(kMaxCollisionSubgroups);
    for (u32 subgroup = kMaxCollisionSubgroups; subgroup > 0; --subgroup) {
        impl.free_collision_subgroups.push_back(subgroup - 1);
    }
    impl.collision_filter_initialized = true;
}

[[nodiscard]] u32 acquire_collision_subgroup(PhysicsWorld::Impl& impl, BodySlot& body) {
    if (body.collision_subgroup != kInvalidCollisionSubgroup) {
        return body.collision_subgroup;
    }
    ensure_collision_filter(impl);
    if (impl.free_collision_subgroups.empty()) {
        return kInvalidCollisionSubgroup;
    }
    const u32 subgroup = impl.free_collision_subgroups.back();
    impl.free_collision_subgroups.pop_back();
    body.collision_subgroup = subgroup;
    const JPH::CollisionGroup group(impl.joint_collision_filter.GetPtr(), 0, subgroup);
    impl.bodies().SetCollisionGroup(body.id, group);
    return subgroup;
}

void release_collision_pair(PhysicsWorld::Impl& impl, JointSlot& slot) {
    if (slot.collision_pair == 0) {
        return;
    }
    const auto found = impl.collision_pair_refs.find(slot.collision_pair);
    if (found != impl.collision_pair_refs.end()) {
        if (--found->second == 0) {
            const u32 low = static_cast<u32>(slot.collision_pair >> 32);
            const u32 high = static_cast<u32>(slot.collision_pair & 0xFFFFFFFFu);
            if (impl.joint_collision_filter != nullptr) {
                impl.joint_collision_filter->EnableCollision(low, high);
            }
            impl.collision_pair_refs.erase(found);
        }
    }
    slot.collision_pair = 0;
}

void disable_collision_pair(PhysicsWorld::Impl& impl, JointSlot& slot, BodySlot& body_a, BodySlot& body_b) {
    const u32 subgroup_a = acquire_collision_subgroup(impl, body_a);
    const u32 subgroup_b = acquire_collision_subgroup(impl, body_b);
    if (subgroup_a == kInvalidCollisionSubgroup || subgroup_b == kInvalidCollisionSubgroup) {
        WHALE_LOG_WARN("physics.joint", "collide_connected cap ({}) reached; joint keeps colliding",
                     kMaxCollisionSubgroups);
        return;
    }

    const u32 low = std::min(subgroup_a, subgroup_b);
    const u32 high = std::max(subgroup_a, subgroup_b);
    const u64 key = (static_cast<u64>(low) << 32) | static_cast<u64>(high);
    const auto found = impl.collision_pair_refs.find(key);
    if (found == impl.collision_pair_refs.end()) {
        impl.joint_collision_filter->DisableCollision(low, high);
        impl.collision_pair_refs.emplace(key, 1);
    } else {
        ++found->second;
    }
    slot.collision_pair = key;
}

} // namespace

bool create_joint_constraint(PhysicsWorld::Impl& impl, JointSlot& slot) {
    BodySlot* body_a_slot = impl.body_slot(slot.desc.body_a);
    if (body_a_slot == nullptr || !body_a_slot->has_body) {
        return false;
    }

    const bool anchored_to_world = !slot.desc.body_b.valid();
    BodySlot* body_b_slot = nullptr;
    if (!anchored_to_world) {
        body_b_slot = impl.body_slot(slot.desc.body_b);
        if (body_b_slot == nullptr || !body_b_slot->has_body) {
            return false;
        }
    }

    JPH::BodyID ids[2] = {body_a_slot->id, anchored_to_world ? JPH::BodyID() : body_b_slot->id};
    const int id_count = anchored_to_world ? 1 : 2;
    JPH::BodyLockMultiWrite lock(impl.system.GetBodyLockInterface(), ids, id_count);

    JPH::Body* body_a = lock.GetBody(0);
    JPH::Body* body_b = anchored_to_world ? &JPH::Body::sFixedToWorld : lock.GetBody(1);
    if (body_a == nullptr || body_b == nullptr) {
        return false;
    }

    const JointDesc& desc = slot.desc;
    const BodyFrames frames = make_frames(desc, *body_a, anchored_to_world ? nullptr : body_b);

    JPH::TwoBodyConstraint* constraint = nullptr;
    switch (desc.type) {
    case JointType::Fixed: {
        JPH::FixedConstraintSettings settings;
        settings.mSpace = JPH::EConstraintSpace::WorldSpace;
        settings.mAutoDetectPoint = false;
        settings.mPoint1 = to_r(frames.point_a);
        settings.mPoint2 = to_r(frames.point_b);
        settings.mAxisX1 = detail::to_jolt(frames.axis_a);
        settings.mAxisY1 = detail::to_jolt(frames.normal_a);
        settings.mAxisX2 = detail::to_jolt(frames.axis_b);
        settings.mAxisY2 = detail::to_jolt(frames.normal_b);
        constraint = settings.Create(*body_a, *body_b);
        break;
    }
    case JointType::Point: {
        JPH::PointConstraintSettings settings;
        settings.mSpace = JPH::EConstraintSpace::WorldSpace;
        settings.mPoint1 = to_r(frames.point_a);
        settings.mPoint2 = to_r(frames.point_b);
        constraint = settings.Create(*body_a, *body_b);
        break;
    }
    case JointType::Hinge: {
        JPH::HingeConstraintSettings settings;
        settings.mSpace = JPH::EConstraintSpace::WorldSpace;
        settings.mPoint1 = to_r(frames.point_a);
        settings.mPoint2 = to_r(frames.point_b);
        settings.mHingeAxis1 = detail::to_jolt(frames.axis_a);
        settings.mHingeAxis2 = detail::to_jolt(frames.axis_b);
        settings.mNormalAxis1 = detail::to_jolt(frames.normal_a);
        settings.mNormalAxis2 = detail::to_jolt(frames.normal_b);
        settings.mLimitsMin = desc.limits ? desc.limit_min : -JPH::JPH_PI;
        settings.mLimitsMax = desc.limits ? desc.limit_max : JPH::JPH_PI;
        settings.mMaxFrictionTorque = desc.max_friction_torque;
        configure_motor(settings.mMotorSettings, desc.motor);
        auto* hinge = static_cast<JPH::HingeConstraint*>(settings.Create(*body_a, *body_b));
        if (hinge != nullptr) {
            hinge->SetMotorState(to_motor_state(desc.motor.mode));
            hinge->SetTargetAngularVelocity(desc.motor.target_velocity);
            hinge->SetTargetAngle(desc.motor.target_position);
        }
        constraint = hinge;
        break;
    }
    case JointType::Slider: {
        JPH::SliderConstraintSettings settings;
        settings.mSpace = JPH::EConstraintSpace::WorldSpace;
        settings.mAutoDetectPoint = false;
        settings.mPoint1 = to_r(frames.point_a);
        settings.mPoint2 = to_r(frames.point_b);
        settings.mSliderAxis1 = detail::to_jolt(frames.axis_a);
        settings.mSliderAxis2 = detail::to_jolt(frames.axis_b);
        settings.mNormalAxis1 = detail::to_jolt(frames.normal_a);
        settings.mNormalAxis2 = detail::to_jolt(frames.normal_b);
        settings.mLimitsMin = desc.limits ? desc.limit_min : -FLT_MAX;
        settings.mLimitsMax = desc.limits ? desc.limit_max : FLT_MAX;
        settings.mMaxFrictionForce = desc.max_friction_force;
        configure_motor(settings.mMotorSettings, desc.motor);
        auto* slider = static_cast<JPH::SliderConstraint*>(settings.Create(*body_a, *body_b));
        if (slider != nullptr) {
            slider->SetMotorState(to_motor_state(desc.motor.mode));
            slider->SetTargetVelocity(desc.motor.target_velocity);
            slider->SetTargetPosition(desc.motor.target_position);
        }
        constraint = slider;
        break;
    }
    case JointType::Distance: {
        JPH::DistanceConstraintSettings settings;
        settings.mSpace = JPH::EConstraintSpace::WorldSpace;
        settings.mPoint1 = to_r(frames.point_a);
        settings.mPoint2 = to_r(frames.point_b);
        if (desc.limits) {
            settings.mMinDistance = desc.min_distance;
            settings.mMaxDistance = desc.max_distance;
        }
        constraint = settings.Create(*body_a, *body_b);
        break;
    }
    case JointType::Cone: {
        JPH::ConeConstraintSettings settings;
        settings.mSpace = JPH::EConstraintSpace::WorldSpace;
        settings.mPoint1 = to_r(frames.point_a);
        settings.mPoint2 = to_r(frames.point_b);
        settings.mTwistAxis1 = detail::to_jolt(frames.axis_a);
        settings.mTwistAxis2 = detail::to_jolt(frames.axis_b);
        settings.mHalfConeAngle = desc.half_cone_angle;
        constraint = settings.Create(*body_a, *body_b);
        break;
    }
    case JointType::SixDOF: {
        JPH::SixDOFConstraintSettings settings;
        settings.mSpace = JPH::EConstraintSpace::WorldSpace;
        settings.mPosition1 = to_r(frames.point_a);
        settings.mPosition2 = to_r(frames.point_b);
        settings.mAxisX1 = detail::to_jolt(frames.axis_a);
        settings.mAxisY1 = detail::to_jolt(frames.normal_a);
        settings.mAxisX2 = detail::to_jolt(frames.axis_b);
        settings.mAxisY2 = detail::to_jolt(frames.normal_b);
        for (int axis = 0; axis < 6; ++axis) {
            settings.mLimitMin[axis] = desc.dof_limit_min[axis];
            settings.mLimitMax[axis] = desc.dof_limit_max[axis];
            settings.mMaxFriction[axis] = desc.dof_friction[axis];
            configure_motor(settings.mMotorSettings[axis], desc.dof_motor[axis]);
        }
        auto* six_dof = static_cast<JPH::SixDOFConstraint*>(settings.Create(*body_a, *body_b));
        if (six_dof != nullptr) {
            for (int axis = 0; axis < 6; ++axis) {
                six_dof->SetMotorState(static_cast<JPH::SixDOFConstraintSettings::EAxis>(axis),
                                       to_motor_state(desc.dof_motor[axis].mode));
            }
            six_dof->SetTargetVelocityCS(
                detail::to_jolt(Vec3{desc.dof_motor[0].target_velocity, desc.dof_motor[1].target_velocity,
                                     desc.dof_motor[2].target_velocity}));
            six_dof->SetTargetPositionCS(
                detail::to_jolt(Vec3{desc.dof_motor[0].target_position, desc.dof_motor[1].target_position,
                                     desc.dof_motor[2].target_position}));
            six_dof->SetTargetAngularVelocityCS(
                detail::to_jolt(Vec3{desc.dof_motor[3].target_velocity, desc.dof_motor[4].target_velocity,
                                     desc.dof_motor[5].target_velocity}));
        }
        constraint = six_dof;
        break;
    }
    case JointType::SwingTwist: {
        JPH::SwingTwistConstraintSettings settings;
        settings.mSpace = JPH::EConstraintSpace::WorldSpace;
        settings.mPosition1 = to_r(frames.point_a);
        settings.mPosition2 = to_r(frames.point_b);
        settings.mTwistAxis1 = detail::to_jolt(frames.axis_a);
        settings.mTwistAxis2 = detail::to_jolt(frames.axis_b);
        settings.mPlaneAxis1 = detail::to_jolt(frames.normal_a);
        settings.mPlaneAxis2 = detail::to_jolt(frames.normal_b);
        settings.mNormalHalfConeAngle = desc.swing_normal_half_angle;
        settings.mPlaneHalfConeAngle = desc.swing_plane_half_angle;
        settings.mTwistMinAngle = desc.twist_min;
        settings.mTwistMaxAngle = desc.twist_max;
        settings.mMaxFrictionTorque = desc.max_friction_torque;
        configure_motor(settings.mSwingMotorSettings, desc.motor);
        configure_motor(settings.mTwistMotorSettings, desc.motor);
        auto* swing = static_cast<JPH::SwingTwistConstraint*>(settings.Create(*body_a, *body_b));
        if (swing != nullptr) {
            swing->SetSwingMotorState(to_motor_state(desc.motor.mode));
            swing->SetTwistMotorState(to_motor_state(desc.motor.mode));
            swing->SetTargetAngularVelocityCS(detail::to_jolt(Vec3{desc.motor.target_velocity, 0.0f, 0.0f}));
        }
        constraint = swing;
        break;
    }
    }

    if (constraint == nullptr) {
        return false;
    }

    // Collision group updates take a body lock of their own, so release the
    // multi-body lock before touching them.
    lock.ReleaseLocks();
    if (!desc.collide_connected && !anchored_to_world) {
        disable_collision_pair(impl, slot, *body_a_slot, *body_b_slot);
    }

    slot.constraint = constraint;
    impl.system.AddConstraint(constraint);
    slot.has_constraint = true;
    slot.linear_impulse = 0.0f;
    slot.angular_impulse = 0.0f;
    slot.force = 0.0f;
    slot.torque = 0.0f;
    return true;
}

void destroy_joint_constraint(PhysicsWorld::Impl& impl, JointSlot& slot) {
    release_collision_pair(impl, slot);
    if (!slot.has_constraint || slot.constraint == nullptr) {
        slot.has_constraint = false;
        slot.constraint = nullptr;
        return;
    }
    impl.system.RemoveConstraint(slot.constraint.GetPtr());
    slot.constraint = nullptr;
    slot.has_constraint = false;
    slot.linear_impulse = 0.0f;
    slot.angular_impulse = 0.0f;
    slot.force = 0.0f;
    slot.torque = 0.0f;
}

void release_body_collision_subgroup(PhysicsWorld::Impl& impl, BodySlot& slot) {
    if (slot.collision_subgroup == kInvalidCollisionSubgroup) {
        return;
    }
    impl.free_collision_subgroups.push_back(slot.collision_subgroup);
    slot.collision_subgroup = kInvalidCollisionSubgroup;
}

void apply_joint_motor(JointSlot& slot, const JointMotorSettings& motor) {
    if (!slot.has_constraint || slot.constraint == nullptr) {
        return;
    }
    switch (slot.desc.type) {
    case JointType::Hinge: {
        auto* hinge = static_cast<JPH::HingeConstraint*>(slot.constraint.GetPtr());
        configure_motor(hinge->GetMotorSettings(), motor);
        hinge->SetMotorState(to_motor_state(motor.mode));
        hinge->SetTargetAngularVelocity(motor.target_velocity);
        hinge->SetTargetAngle(motor.target_position);
        break;
    }
    case JointType::Slider: {
        auto* slider = static_cast<JPH::SliderConstraint*>(slot.constraint.GetPtr());
        configure_motor(slider->GetMotorSettings(), motor);
        slider->SetMotorState(to_motor_state(motor.mode));
        slider->SetTargetVelocity(motor.target_velocity);
        slider->SetTargetPosition(motor.target_position);
        break;
    }
    case JointType::SixDOF: {
        auto* six_dof = static_cast<JPH::SixDOFConstraint*>(slot.constraint.GetPtr());
        configure_motor(six_dof->GetMotorSettings(JPH::SixDOFConstraintSettings::TranslationX), motor);
        six_dof->SetMotorState(JPH::SixDOFConstraintSettings::TranslationX, to_motor_state(motor.mode));
        six_dof->SetTargetPositionCS(detail::to_jolt(Vec3{motor.target_position, 0.0f, 0.0f}));
        six_dof->SetTargetVelocityCS(detail::to_jolt(Vec3{motor.target_velocity, 0.0f, 0.0f}));
        break;
    }
    case JointType::SwingTwist: {
        auto* swing = static_cast<JPH::SwingTwistConstraint*>(slot.constraint.GetPtr());
        configure_motor(swing->GetSwingMotorSettings(), motor);
        configure_motor(swing->GetTwistMotorSettings(), motor);
        swing->SetSwingMotorState(to_motor_state(motor.mode));
        swing->SetTwistMotorState(to_motor_state(motor.mode));
        break;
    }
    case JointType::Fixed:
    case JointType::Point:
    case JointType::Distance:
    case JointType::Cone:
        break;
    }
}

void apply_joint_limits(JointSlot& slot, bool enabled, f32 limit_min, f32 limit_max) {
    if (!slot.has_constraint || slot.constraint == nullptr) {
        return;
    }
    if (limit_min > limit_max) {
        std::swap(limit_min, limit_max);
    }
    switch (slot.desc.type) {
    case JointType::Hinge: {
        auto* hinge = static_cast<JPH::HingeConstraint*>(slot.constraint.GetPtr());
        if (enabled) {
            hinge->SetLimits(limit_min, limit_max);
        } else {
            hinge->SetLimits(-JPH::JPH_PI, JPH::JPH_PI);
        }
        break;
    }
    case JointType::Slider: {
        auto* slider = static_cast<JPH::SliderConstraint*>(slot.constraint.GetPtr());
        if (enabled) {
            slider->SetLimits(limit_min, limit_max);
        } else {
            slider->SetLimits(-FLT_MAX, FLT_MAX);
        }
        break;
    }
    case JointType::Distance: {
        auto* distance = static_cast<JPH::DistanceConstraint*>(slot.constraint.GetPtr());
        if (enabled) {
            distance->SetDistance(limit_min, limit_max);
        } else {
            distance->SetDistance(0.0f, FLT_MAX);
        }
        break;
    }
    case JointType::Cone: {
        auto* cone = static_cast<JPH::ConeConstraint*>(slot.constraint.GetPtr());
        cone->SetHalfConeAngle(enabled ? std::max(limit_min, limit_max) : JPH::JPH_PI);
        break;
    }
    case JointType::Fixed:
    case JointType::Point:
    case JointType::SixDOF:
    case JointType::SwingTwist:
        break;
    }
}

void update_joint_impulses(PhysicsWorld::Impl& impl, JointSlot& slot) {
    (void)impl;
    slot.linear_impulse = 0.0f;
    slot.angular_impulse = 0.0f;
    if (!slot.has_constraint || slot.constraint == nullptr) {
        return;
    }

    switch (slot.desc.type) {
    case JointType::Fixed: {
        const auto* constraint = static_cast<const JPH::FixedConstraint*>(slot.constraint.GetPtr());
        slot.linear_impulse = vec_length(constraint->GetTotalLambdaPosition());
        slot.angular_impulse = vec_length(constraint->GetTotalLambdaRotation());
        break;
    }
    case JointType::Point: {
        const auto* constraint = static_cast<const JPH::PointConstraint*>(slot.constraint.GetPtr());
        slot.linear_impulse = vec_length(constraint->GetTotalLambdaPosition());
        break;
    }
    case JointType::Hinge: {
        const auto* constraint = static_cast<const JPH::HingeConstraint*>(slot.constraint.GetPtr());
        const JPH::Vector<2> rotation = constraint->GetTotalLambdaRotation();
        const f32 angular = rotation[0] * rotation[0] + rotation[1] * rotation[1];
        const f32 limits = constraint->GetTotalLambdaRotationLimits();
        const f32 motor = constraint->GetTotalLambdaMotor();
        slot.linear_impulse = vec_length(constraint->GetTotalLambdaPosition());
        slot.angular_impulse = std::sqrt(angular + limits * limits + motor * motor);
        break;
    }
    case JointType::Slider: {
        const auto* constraint = static_cast<const JPH::SliderConstraint*>(slot.constraint.GetPtr());
        const JPH::Vec3 rotation = constraint->GetTotalLambdaRotation();
        const JPH::Vector<2> position = constraint->GetTotalLambdaPosition();
        const f32 linear = std::sqrt(position[0] * position[0] + position[1] * position[1]);
        const f32 limits = constraint->GetTotalLambdaPositionLimits();
        const f32 motor = constraint->GetTotalLambdaMotor();
        slot.linear_impulse = std::sqrt(linear * linear + limits * limits + motor * motor);
        slot.angular_impulse = vec_length(rotation);
        break;
    }
    case JointType::Distance: {
        const auto* constraint = static_cast<const JPH::DistanceConstraint*>(slot.constraint.GetPtr());
        slot.linear_impulse = std::fabs(constraint->GetTotalLambdaPosition());
        break;
    }
    case JointType::Cone: {
        const auto* constraint = static_cast<const JPH::ConeConstraint*>(slot.constraint.GetPtr());
        slot.linear_impulse = vec_length(constraint->GetTotalLambdaPosition());
        slot.angular_impulse = std::fabs(constraint->GetTotalLambdaRotation());
        break;
    }
    case JointType::SixDOF: {
        const auto* constraint = static_cast<const JPH::SixDOFConstraint*>(slot.constraint.GetPtr());
        const JPH::Vec3 linear = constraint->GetTotalLambdaPosition();
        const JPH::Vec3 angular = constraint->GetTotalLambdaRotation();
        const JPH::Vec3 linear_motor = constraint->GetTotalLambdaMotorTranslation();
        const JPH::Vec3 angular_motor = constraint->GetTotalLambdaMotorRotation();
        slot.linear_impulse = std::sqrt(linear.LengthSq() + linear_motor.LengthSq());
        slot.angular_impulse = std::sqrt(angular.LengthSq() + angular_motor.LengthSq());
        break;
    }
    case JointType::SwingTwist: {
        const auto* constraint = static_cast<const JPH::SwingTwistConstraint*>(slot.constraint.GetPtr());
        const f32 twist = constraint->GetTotalLambdaTwist();
        const f32 swing_y = constraint->GetTotalLambdaSwingY();
        const f32 swing_z = constraint->GetTotalLambdaSwingZ();
        const JPH::Vec3 motor = constraint->GetTotalLambdaMotor();
        slot.angular_impulse =
            std::sqrt(twist * twist + swing_y * swing_y + swing_z * swing_z + motor.LengthSq());
        break;
    }
    }
}

f32 joint_primary_value(const PhysicsWorld::Impl& impl, const JointSlot& slot) {
    if (!slot.has_constraint || slot.constraint == nullptr) {
        return 0.0f;
    }

    switch (slot.desc.type) {
    case JointType::Hinge:
        return static_cast<const JPH::HingeConstraint*>(slot.constraint.GetPtr())->GetCurrentAngle();
    case JointType::Slider:
        return static_cast<const JPH::SliderConstraint*>(slot.constraint.GetPtr())->GetCurrentPosition();
    case JointType::Distance: {
        const BodySlot* body_a = impl.body_slot(slot.desc.body_a);
        if (body_a == nullptr || !body_a->has_body) {
            return 0.0f;
        }
        JPH::RVec3 position_a;
        JPH::Quat rotation_a;
        impl.bodies().GetPositionAndRotation(body_a->id, position_a, rotation_a);
        const Vec3 point_a = detail::from_jolt(position_a) +
                             detail::from_jolt(rotation_a * detail::to_jolt(slot.desc.pivot_a));

        Vec3 point_b = slot.desc.pivot_b;
        if (slot.desc.body_b.valid()) {
            const BodySlot* body_b = impl.body_slot(slot.desc.body_b);
            if (body_b == nullptr || !body_b->has_body) {
                return 0.0f;
            }
            JPH::RVec3 position_b;
            JPH::Quat rotation_b;
            impl.bodies().GetPositionAndRotation(body_b->id, position_b, rotation_b);
            point_b = detail::from_jolt(position_b) +
                      detail::from_jolt(rotation_b * detail::to_jolt(slot.desc.pivot_b));
        }
        return length(point_b - point_a);
    }
    case JointType::SwingTwist: {
        const auto* constraint = static_cast<const JPH::SwingTwistConstraint*>(slot.constraint.GetPtr());
        const JPH::Quat rotation = constraint->GetRotationInConstraintSpace();
        return 2.0f * std::atan2(rotation.GetX(), rotation.GetW());
    }
    case JointType::Fixed:
    case JointType::Point:
    case JointType::Cone:
    case JointType::SixDOF:
        return 0.0f;
    }
    return 0.0f;
}

} // namespace whale::physics
