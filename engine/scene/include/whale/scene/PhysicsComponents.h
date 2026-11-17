#pragma once

#include "whale/math/Quat.h"
#include "whale/math/Vec.h"
#include "whale/physics/PhysicsTypes.h"
#include "whale/scene/Entity.h"

namespace whale {

// Root entity physics body. Bodies are not parented in M9: Jolt has no
// hierarchy, and local/world conversion needs a use case before it is added.
struct RigidBodyComponent {
    physics::BodyHandle body{};
    physics::MotionType motion = physics::MotionType::Dynamic;
    physics::Layer layer = physics::Layer::Dynamic;
    physics::ShapeDesc shape{};

    // Zero means "derive from shape density".
    f32 mass = 0.0f;
    // Shape-origin-relative centre of mass. Vehicles use a negative Y offset.
    Vec3 center_of_mass_offset{};
    f32 friction = 0.5f;
    f32 restitution = 0.0f;
    f32 linear_damping = 0.05f;
    f32 angular_damping = 0.05f;

    bool allow_sleep = true;
    bool ccd = false;
    bool sensor = false;
    bool allow_motion_change = false;
    bool teleport_requested = false;

    // Render interpolation state. prev is captured immediately before a fixed
    // step; curr is written back after it.
    Vec3 prev_position{};
    Quat prev_rotation = Quat::identity();
    Vec3 curr_position{};
    Quat curr_rotation = Quat::identity();
};

struct CharacterComponent {
    physics::CharacterHandle character{};

    f32 radius = 0.3f;
    f32 half_height = 0.6f;
    f32 max_slope_deg = 50.0f;
    f32 step_height = 0.4f;
    f32 mass = 70.0f;
    f32 max_strength = 250.0f;
    f32 jump_speed = 5.5f;
    f32 gravity_scale = 1.0f;
    bool inner_body = true;

    Vec3 desired_velocity{};
    bool want_jump = false;

    bool on_ground = false;
    bool on_steep_ground = false;
};

// Joint authored on any entity. body_a/body_b identify the entities that own
// the two RigidBodyComponents; kInvalidEntity in body_b anchors the joint to
// the world. settings.body_a / settings.body_b are runtime BodyHandles filled
// in by PhysicsSyncSystem and must not be authored. They are reset on load.
struct JointComponent {
    physics::JointHandle joint{};
    Entity body_a = kInvalidEntity;
    Entity body_b = kInvalidEntity;
    physics::JointDesc settings{};
};

// Wheeled vehicle authored on the entity that owns the RigidBodyComponent.
// The physics body must exist before the vehicle: PhysicsSyncSystem resolves
// `body` after the rigid body pass. Input is gameplay-owned; state is a
// readback for HUDs, cameras, and wheel visuals.
struct VehicleComponent {
    physics::VehicleHandle vehicle{};
    Entity body = kInvalidEntity;

    // Pre-filled with the built-in sports-buggy preset. Tune wheels, engine,
    // gearbox, and differentials here; `settings.body` is runtime-only.
    physics::VehicleDesc settings = physics::default_wheeled_vehicle();
    physics::VehicleInput input{};

    physics::VehicleState state{};
    physics::WheelState wheels[physics::kMaxVehicleWheels]{};
    u32 wheel_count = 0;

    // Gameplay steering assist: scale the steer input down with speed and
    // ramp it in instead of snapping to full lock. Disable for raw input.
    bool steering_assist = true;
    f32 steer_ramp_rate = 4.5f; // units/second of normalized input
};

// Interpolation is deliberately renderer-free: callers sample after tick().
[[nodiscard]] inline Vec3 interpolated_position(const RigidBodyComponent& body, f32 alpha) {
    return body.prev_position + (body.curr_position - body.prev_position) * alpha;
}

[[nodiscard]] inline Quat interpolated_rotation(const RigidBodyComponent& body, f32 alpha) {
    return Quat::slerp(body.prev_rotation, body.curr_rotation, alpha);
}

} // namespace whale
