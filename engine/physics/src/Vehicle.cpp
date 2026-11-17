#include "PhysicsWorldImpl.h"

#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Vehicle/VehicleAntiRollBar.h>
#include <Jolt/Physics/Vehicle/VehicleDifferential.h>
#include <Jolt/Physics/Vehicle/VehicleEngine.h>
#include <Jolt/Physics/Vehicle/VehicleTransmission.h>
#include <Jolt/Physics/Vehicle/WheeledVehicleController.h>
#include <algorithm>
#include <cmath>

namespace whale::physics {

namespace {

constexpr f32 kPi = 3.14159265358979323846f;
constexpr f32 kDegToRad = kPi / 180.0f;

[[nodiscard]] Vec3 safe_normalize(const Vec3& value, const Vec3& fallback) {
    const f32 squared = length_squared(value);
    if (squared <= 1.0e-12f) {
        return fallback;
    }
    return value / std::sqrt(squared);
}

[[nodiscard]] JPH::WheelSettingsWV* make_wheel_settings(const WheelDesc& wheel) {
    auto* settings = new JPH::WheelSettingsWV;
    settings->mPosition = detail::to_jolt(wheel.position);
    settings->mSuspensionDirection =
        detail::to_jolt(safe_normalize(wheel.suspension_direction, Vec3{0.0f, -1.0f, 0.0f}));
    settings->mSteeringAxis = detail::to_jolt(safe_normalize(wheel.steering_axis, Vec3{0.0f, 1.0f, 0.0f}));
    settings->mWheelUp = detail::to_jolt(safe_normalize(wheel.wheel_up, Vec3{0.0f, 1.0f, 0.0f}));
    settings->mWheelForward = detail::to_jolt(safe_normalize(wheel.wheel_forward, Vec3{0.0f, 0.0f, -1.0f}));
    settings->mSuspensionMinLength = std::max(0.0f, wheel.suspension_min_length);
    settings->mSuspensionMaxLength =
        std::max(settings->mSuspensionMinLength + 0.01f, wheel.suspension_max_length);
    settings->mSuspensionPreloadLength = std::max(0.0f, wheel.suspension_preload);
    settings->mSuspensionSpring.mMode = JPH::ESpringMode::FrequencyAndDamping;
    settings->mSuspensionSpring.mFrequency = std::max(0.0f, wheel.suspension_frequency);
    settings->mSuspensionSpring.mDamping = std::max(0.0f, wheel.suspension_damping);
    settings->mRadius = std::max(0.01f, wheel.radius);
    settings->mWidth = std::max(0.01f, wheel.width);
    settings->mInertia = std::max(0.01f, wheel.inertia);
    settings->mAngularDamping = std::max(0.0f, wheel.angular_damping);
    settings->mMaxSteerAngle = std::clamp(wheel.max_steer_angle_deg * kDegToRad, 0.0f, 0.5f * kPi);
    settings->mMaxBrakeTorque = std::max(0.0f, wheel.max_brake_torque);
    settings->mMaxHandBrakeTorque = std::max(0.0f, wheel.max_hand_brake_torque);
    settings->mEnableSuspensionForcePoint = wheel.fixed_force_point;
    // A fixed force point at the neutral wheel centre keeps the car stable on
    // the courtyard mesh and avoids the contact-point spike on steps.
    settings->mSuspensionForcePoint =
        settings->mPosition + 0.5f * (settings->mSuspensionMinLength + settings->mSuspensionMaxLength) *
                                  settings->mSuspensionDirection;
    return settings;
}

[[nodiscard]] Array<VehicleDifferentialDesc> derive_differentials(const VehicleDesc& desc) {
    Array<VehicleDifferentialDesc> result;
    const u32 count = static_cast<u32>(desc.wheels.size());
    if (count >= 4 && desc.four_wheel_drive) {
        VehicleDifferentialDesc front;
        front.left_wheel = 0;
        front.right_wheel = 1;
        front.ratio = 3.6f;
        front.engine_torque_ratio = 0.5f;
        result.push_back(front);
        VehicleDifferentialDesc rear;
        rear.left_wheel = 2;
        rear.right_wheel = 3;
        rear.ratio = 3.6f;
        rear.engine_torque_ratio = 0.5f;
        result.push_back(rear);
        return result;
    }

    VehicleDifferentialDesc differential;
    differential.ratio = 3.6f;
    if (count >= 4) {
        // Rear axle by convention: indices 2 and 3.
        differential.left_wheel = 2;
        differential.right_wheel = 3;
    } else if (count == 2) {
        differential.left_wheel = 0;
        differential.right_wheel = 1;
    } else {
        differential.left_wheel = 0;
        differential.right_wheel = -1;
    }
    result.push_back(differential);
    return result;
}

// Jolt indexes its own wheel array with a differential's wheel indices and does not range
// check them: WheeledVehicleController reads `d.mLeftWheel != -1 ? wheels[d.mLeftWheel] : nullptr`,
// so a descriptor naming wheel 9 of a four-wheel car reads past the array (Jolt's Array
// operator[] asserts `inIdx < mSize` and is unchecked in a release build), and any negative
// index other than -1 does the same. -1 stays legal: it is Jolt's "no wheel on this side".
[[nodiscard]] bool differential_names_real_wheels(const VehicleDifferentialDesc& differential,
                                                  usize wheel_count) {
    const auto valid = [wheel_count](i32 index) {
        return index == -1 || (index >= 0 && static_cast<usize>(index) < wheel_count);
    };
    return valid(differential.left_wheel) && valid(differential.right_wheel);
}

void add_transmission(JPH::VehicleTransmissionSettings& target, const VehicleTransmissionDesc& source) {
    target.mMode = source.automatic ? JPH::ETransmissionMode::Auto : JPH::ETransmissionMode::Manual;
    target.mGearRatios.clear();
    const u32 count = std::clamp(source.gear_count, 1u, 6u);
    for (u32 index = 0; index < count; ++index) {
        if (source.gear_ratios[index] != 0.0f) {
            target.mGearRatios.push_back(source.gear_ratios[index]);
        }
    }
    if (target.mGearRatios.empty()) {
        target.mGearRatios.push_back(3.0f);
    }
    target.mReverseGearRatios.clear();
    target.mReverseGearRatios.push_back(source.reverse_gear_ratio);
    target.mSwitchTime = std::max(0.0f, source.switch_time);
    target.mClutchReleaseTime = std::max(0.0f, source.clutch_release_time);
    target.mSwitchLatency = std::max(0.0f, source.switch_latency);
    target.mShiftUpRPM = std::max(1.0f, source.shift_up_rpm);
    target.mShiftDownRPM = std::max(0.0f, source.shift_down_rpm);
    target.mClutchStrength = std::max(0.0f, source.clutch_strength);
}

} // namespace

BodyDesc default_vehicle_body() {
    BodyDesc body;
    body.shape = ShapeDesc::box(Vec3{0.90f, 0.32f, 1.95f});
    body.motion = MotionType::Dynamic;
    body.layer = Layer::Dynamic;
    body.mass = 900.0f;
    body.friction = 0.6f;
    body.restitution = 0.0f;
    body.linear_damping = 0.02f;
    body.angular_damping = 0.05f;
    body.allow_sleep = true;
    body.ccd = false;
    body.enhanced_internal_edge_removal = true;
    // Lower the centre of mass by 45 cm without shrinking the body. This is
    // the main reason the car stays upright at 30 m/s.
    body.center_of_mass_offset = Vec3{0.0f, -0.45f, 0.0f};
    return body;
}

VehicleDesc default_wheeled_vehicle() {
    VehicleDesc desc;
    desc.wheels.reserve(4);

    const auto add_wheel = [&desc](f32 x, f32 z, bool front) {
        WheelDesc wheel;
        wheel.position = Vec3{x, -0.08f, z};
        wheel.radius = 0.36f;
        wheel.width = 0.25f;
        wheel.suspension_min_length = 0.12f;
        wheel.suspension_max_length = 0.36f;
        wheel.suspension_frequency = 2.2f;
        wheel.suspension_damping = 0.9f;
        wheel.inertia = 1.1f;
        wheel.angular_damping = 0.12f;
        wheel.max_brake_torque = 2400.0f;
        wheel.max_hand_brake_torque = front ? 0.0f : 3200.0f;
        wheel.max_steer_angle_deg = front ? 32.0f : 0.0f;
        desc.wheels.push_back(wheel);
    };

    // Front-left, front-right, rear-left, rear-right. -Z is forward, +X right.
    add_wheel(-0.84f, -1.28f, true);
    add_wheel(0.84f, -1.28f, true);
    add_wheel(-0.84f, 1.28f, false);
    add_wheel(0.84f, 1.28f, false);

    desc.engine.max_torque = 620.0f;
    desc.engine.min_rpm = 900.0f;
    desc.engine.max_rpm = 7200.0f;
    desc.engine.inertia = 0.45f;
    desc.engine.angular_damping = 0.2f;

    desc.transmission.automatic = true;
    desc.transmission.gear_count = 5;
    desc.transmission.clutch_strength = 18.0f;

    desc.four_wheel_drive = true;
    desc.differentials.reserve(2);
    VehicleDifferentialDesc front;
    front.left_wheel = 0;
    front.right_wheel = 1;
    front.ratio = 3.6f;
    front.engine_torque_ratio = 0.42f;
    desc.differentials.push_back(front);
    VehicleDifferentialDesc rear;
    rear.left_wheel = 2;
    rear.right_wheel = 3;
    rear.ratio = 3.6f;
    rear.engine_torque_ratio = 0.58f;
    desc.differentials.push_back(rear);

    desc.anti_roll_bars = true;
    desc.anti_roll_stiffness = 2600.0f;
    desc.grip_scale = 1.35f;
    desc.max_pitch_roll_angle_deg = 60.0f;
    return desc;
}

bool create_vehicle_constraint(PhysicsWorld::Impl& impl, VehicleSlot& slot) {
    const VehicleDesc& desc = slot.desc;
    BodySlot* body_slot = impl.body_slot(desc.body);
    if (body_slot == nullptr || !body_slot->has_body) {
        return false;
    }
    if (body_slot->desc.motion != MotionType::Dynamic || desc.wheels.empty()) {
        return false;
    }

    JPH::BodyLockWrite lock(impl.system.GetBodyLockInterface(), body_slot->id);
    if (!lock.Succeeded()) {
        return false;
    }

    JPH::VehicleConstraintSettings settings;
    settings.mUp = detail::to_jolt(safe_normalize(desc.up, Vec3{0.0f, 1.0f, 0.0f}));
    settings.mForward = detail::to_jolt(safe_normalize(desc.forward, Vec3{0.0f, 0.0f, -1.0f}));
    settings.mMaxPitchRollAngle = std::clamp(desc.max_pitch_roll_angle_deg, 0.0f, 180.0f) * kDegToRad;
    settings.mWheels.reserve(desc.wheels.size());
    for (const WheelDesc& wheel : desc.wheels) {
        settings.mWheels.push_back(make_wheel_settings(wheel));
    }

    auto* controller = new JPH::WheeledVehicleControllerSettings;
    controller->mEngine.mMaxTorque = std::max(0.0f, desc.engine.max_torque);
    controller->mEngine.mMinRPM = std::max(1.0f, desc.engine.min_rpm);
    controller->mEngine.mMaxRPM = std::max(controller->mEngine.mMinRPM + 1.0f, desc.engine.max_rpm);
    controller->mEngine.mInertia = std::max(0.01f, desc.engine.inertia);
    controller->mEngine.mAngularDamping = std::max(0.0f, desc.engine.angular_damping);
    add_transmission(controller->mTransmission, desc.transmission);

    Array<VehicleDifferentialDesc> derived = desc.differentials;
    if (derived.empty()) {
        derived = derive_differentials(desc);
    }
    controller->mDifferentials.reserve(derived.size());
    for (const VehicleDifferentialDesc& source : derived) {
        if (!differential_names_real_wheels(source, desc.wheels.size())) {
            WHALE_LOG_WARN("physics.vehicle",
                           "differential names wheels {} and {} but the vehicle has {}; dropped",
                           source.left_wheel, source.right_wheel, desc.wheels.size());
            continue;
        }
        JPH::VehicleDifferentialSettings differential;
        differential.mLeftWheel = source.left_wheel;
        differential.mRightWheel = source.right_wheel;
        differential.mDifferentialRatio = std::max(0.01f, source.ratio);
        differential.mLeftRightSplit = std::clamp(source.left_right_split, 0.0f, 1.0f);
        differential.mLimitedSlipRatio = std::max(1.0f, source.limited_slip_ratio);
        differential.mEngineTorqueRatio = std::max(0.0f, source.engine_torque_ratio);
        controller->mDifferentials.push_back(differential);
    }

    // A differential list that lost every entry (or a caller that supplied only bogus wheels)
    // cannot simply stay empty: Jolt asserts that the clutch-to-differential factors sum to 1
    // (WheeledVehicleController::PreStep), which no empty list can satisfy. Synthesize the first
    // real axle instead, so the car still drives on wheels 0 and 1.
    if (controller->mDifferentials.empty()) {
        JPH::VehicleDifferentialSettings fallback;
        fallback.mLeftWheel = 0;
        fallback.mRightWheel = desc.wheels.size() >= 2 ? 1 : -1;
        fallback.mDifferentialRatio = 3.6f;
        fallback.mEngineTorqueRatio = 1.0f;
        controller->mDifferentials.push_back(fallback);
        WHALE_LOG_WARN("physics.vehicle",
                       "no usable differential in the descriptor; driving wheels 0 and {}",
                       fallback.mRightWheel);
    }

    // Jolt splits the engine torque by these factors and documents "make sure the sum of all
    // differentials is 1" without checking it. A descriptor that leaves the per-differential
    // default of 1.0 (two differentials, torque sum 2) or that loses one differential to the
    // wheel check above hands the engine the wrong share, and Jolt's clutch-to-differential
    // ratios then trip its own sum assert in a build with asserts. Normalizing leaves a correct
    // descriptor alone (0.42 + 0.58 already sums to 1) and gives an all-zero one equal shares.
    if (!controller->mDifferentials.empty()) {
        f32 torque_total = 0.0f;
        for (const JPH::VehicleDifferentialSettings& differential : controller->mDifferentials) {
            torque_total += differential.mEngineTorqueRatio;
        }
        if (torque_total > 1.0e-6f) {
            for (JPH::VehicleDifferentialSettings& differential : controller->mDifferentials) {
                differential.mEngineTorqueRatio /= torque_total;
            }
        } else {
            const f32 share = 1.0f / static_cast<f32>(controller->mDifferentials.size());
            for (JPH::VehicleDifferentialSettings& differential : controller->mDifferentials) {
                differential.mEngineTorqueRatio = share;
            }
        }
    }
    settings.mController = controller;

    if (desc.anti_roll_bars && desc.wheels.size() >= 4) {
        JPH::VehicleAntiRollBar front;
        front.mLeftWheel = 0;
        front.mRightWheel = 1;
        front.mStiffness = desc.anti_roll_stiffness;
        settings.mAntiRollBars.push_back(front);
        JPH::VehicleAntiRollBar rear;
        rear.mLeftWheel = 2;
        rear.mRightWheel = 3;
        rear.mStiffness = desc.anti_roll_stiffness;
        settings.mAntiRollBars.push_back(rear);
    }

    auto* constraint = new JPH::VehicleConstraint(lock.GetBody(), settings);

    if (desc.sphere_cast) {
        slot.tester = new JPH::VehicleCollisionTesterCastSphere(
            to_jolt_layer(desc.wheel_layer), std::max(0.01f, desc.sphere_cast_radius),
            detail::to_jolt(safe_normalize(desc.up, Vec3{0.0f, 1.0f, 0.0f})),
            std::clamp(desc.max_slope_deg, 0.0f, 90.0f) * kDegToRad);
    } else {
        slot.tester = new JPH::VehicleCollisionTesterRay(
            to_jolt_layer(desc.wheel_layer), detail::to_jolt(safe_normalize(desc.up, Vec3{0.0f, 1.0f, 0.0f})),
            std::clamp(desc.max_slope_deg, 0.0f, 90.0f) * kDegToRad);
    }
    constraint->SetVehicleCollisionTester(slot.tester.GetPtr());

    const f32 grip = std::max(0.0f, desc.grip_scale);
    constraint->SetCombineFriction([grip](JPH::uint, float& longitudinal, float& lateral,
                                          const JPH::Body& body, const JPH::SubShapeID&) {
        const float body_friction = std::max(0.0f, body.GetFriction());
        longitudinal = std::sqrt(std::max(0.0f, longitudinal * body_friction)) * grip;
        lateral = std::sqrt(std::max(0.0f, lateral * body_friction)) * grip;
    });

    auto* wheeled = static_cast<JPH::WheeledVehicleController*>(constraint->GetController());
    const f32 longitudinal_scale = std::max(0.0f, desc.longitudinal_impulse_scale);
    const f32 lateral_scale = std::max(0.0f, desc.lateral_impulse_scale);
    wheeled->SetTireMaxImpulseCallback(
        [longitudinal_scale, lateral_scale](JPH::uint, float& longitudinal_impulse, float& lateral_impulse,
                                            float suspension_impulse, float longitudinal_friction,
                                            float lateral_friction, float, float, float) {
            longitudinal_impulse = longitudinal_scale * longitudinal_friction * suspension_impulse;
            lateral_impulse = lateral_scale * lateral_friction * suspension_impulse;
        });

    wheeled->SetDriverInput(slot.input.forward, slot.input.right, slot.input.brake, slot.input.hand_brake);

    lock.ReleaseLock();

    slot.constraint = constraint;
    impl.system.AddConstraint(constraint);
    // The vehicle is a step listener: forgetting this leaves a car that never
    // applies suspension or tire forces.
    impl.system.AddStepListener(constraint);
    slot.has_constraint = true;
    return true;
}

void destroy_vehicle_constraint(PhysicsWorld::Impl& impl, VehicleSlot& slot) {
    if (slot.has_constraint && slot.constraint != nullptr) {
        impl.system.RemoveStepListener(slot.constraint.GetPtr());
        impl.system.RemoveConstraint(slot.constraint.GetPtr());
    }
    slot.constraint = nullptr;
    slot.tester = nullptr;
    slot.has_constraint = false;
}

} // namespace whale::physics
