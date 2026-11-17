#include "whale/scene/systems/PhysicsSyncSystem.h"

#include "whale/core/Log.h"
#include "whale/physics/DestructibleComponent.h"
#include "whale/scene/Components.h"
#include "whale/scene/Hierarchy.h"
#include "whale/scene/Registry.h"
#include "whale/scene/TransformSystem.h"

#include <algorithm>
#include <cmath>

namespace whale {

namespace {

[[nodiscard]] bool same_position(const Vec3& a, const Vec3& b) {
    return length_squared(a - b) <= 1.0e-8f;
}

[[nodiscard]] bool same_rotation(const Quat& a, const Quat& b) {
    return std::fabs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w) >= 1.0f - 1.0e-6f;
}

[[nodiscard]] physics::BodyDesc make_body_desc(Entity entity, const RigidBodyComponent& body,
                                               const Transform& transform) {
    physics::BodyDesc desc;
    desc.shape = body.shape;
    desc.motion = body.motion;
    desc.layer = body.layer;
    desc.position = transform.position;
    desc.rotation = transform.rotation;
    desc.user_data = static_cast<u64>(entity);
    desc.mass = body.mass;
    desc.center_of_mass_offset = body.center_of_mass_offset;
    desc.friction = body.friction;
    desc.restitution = body.restitution;
    desc.linear_damping = body.linear_damping;
    desc.angular_damping = body.angular_damping;
    desc.allow_sleep = body.allow_sleep;
    desc.ccd = body.ccd;
    desc.sensor = body.sensor;
    desc.allow_motion_change = body.allow_motion_change;
    return desc;
}

[[nodiscard]] bool resolve_body_handle(const Registry& registry, Entity entity,
                                       physics::BodyHandle& out_handle) {
    const RigidBodyComponent* body = registry.try_get<RigidBodyComponent>(entity);
    if (body == nullptr || !body->body.valid()) {
        return false;
    }
    out_handle = body->body;
    return true;
}

[[nodiscard]] physics::CharacterDesc make_character_desc(Entity entity, const CharacterComponent& character) {
    physics::CharacterDesc desc;
    desc.radius = character.radius;
    desc.half_height = character.half_height;
    desc.max_slope_deg = character.max_slope_deg;
    desc.step_height = character.step_height;
    desc.mass = character.mass;
    desc.max_strength = character.max_strength;
    desc.jump_speed = character.jump_speed;
    desc.gravity_scale = character.gravity_scale;
    desc.inner_body = character.inner_body;
    desc.layer = physics::Layer::Character;
    desc.user_data = static_cast<u64>(entity);
    return desc;
}

} // namespace

void PhysicsSyncSystem::sync_in(Scene& scene, f32 fixed_dt) {
    Registry& registry = scene.registry();
    const Hierarchy& hierarchy = scene.hierarchy();

    registry.each_entity([&](Entity entity) {
        if (RigidBodyComponent* body = registry.try_get<RigidBodyComponent>(entity)) {
            TransformComponent* transform = registry.try_get<TransformComponent>(entity);
            if (transform == nullptr) {
                return;
            }

            // Jolt has no hierarchy. A parented body would need world/local
            // conversion that M9 deliberately does not implement.
            WHALE_ASSERT(hierarchy.parent(entity) == kInvalidEntity,
                       "RigidBodyComponent cannot be parented in M9");
            if (hierarchy.parent(entity) != kInvalidEntity) {
                WHALE_LOG_WARN("scene.physics", "ignoring parented rigid body entity {}", entity);
                return;
            }

            // A broken destructible no longer has an intact body. Clearing the
            // stale handle here stops the normal "create on first sync" path
            // from resurrecting it every tick; debris owns the visual result.
            if (const DestructibleComponent* destructible = registry.try_get<DestructibleComponent>(entity);
                destructible != nullptr && destructible->broken) {
                body->body = physics::kInvalidBody;
                return;
            }

            const Transform& local = transform->local;
            if (!body->body.valid()) {
                body->body = world_.create_body(make_body_desc(entity, *body, local));
                body->prev_position = local.position;
                body->curr_position = local.position;
                body->prev_rotation = local.rotation;
                body->curr_rotation = local.rotation;
                return;
            }

            if (body->teleport_requested) {
                world_.set_body_position(body->body, local.position, local.rotation, true);
                body->teleport_requested = false;
                body->prev_position = local.position;
                body->curr_position = local.position;
                body->prev_rotation = local.rotation;
                body->curr_rotation = local.rotation;
                return;
            }

            switch (body->motion) {
            case physics::MotionType::Dynamic:
                // Gameplay owns velocity and impulses; the transform is an
                // output for dynamic bodies.
                body->prev_position = body->curr_position;
                body->prev_rotation = body->curr_rotation;
                break;
            case physics::MotionType::Kinematic:
                body->prev_position = body->curr_position;
                body->prev_rotation = body->curr_rotation;
                world_.move_kinematic(body->body, local.position, local.rotation, fixed_dt);
                break;
            case physics::MotionType::Static:
                if (!same_position(local.position, body->curr_position) ||
                    !same_rotation(local.rotation, body->curr_rotation)) {
                    world_.set_body_position(body->body, local.position, local.rotation, true);
                    body->prev_position = local.position;
                    body->curr_position = local.position;
                    body->prev_rotation = local.rotation;
                    body->curr_rotation = local.rotation;
                }
                break;
            }
        }

        if (CharacterComponent* character = registry.try_get<CharacterComponent>(entity)) {
            TransformComponent* transform = registry.try_get<TransformComponent>(entity);
            if (transform == nullptr) {
                return;
            }
            WHALE_ASSERT(hierarchy.parent(entity) == kInvalidEntity,
                       "CharacterComponent cannot be parented in M9");

            if (!character->character.valid()) {
                character->character =
                    world_.create_character(make_character_desc(entity, *character),
                                            transform->local.position, transform->local.rotation);
            }
            if (character->character.valid()) {
                world_.set_character_input(character->character, character->desired_velocity,
                                           character->want_jump);
            }
        }

        if (VehicleComponent* vehicle = registry.try_get<VehicleComponent>(entity)) {
            const RigidBodyComponent* body = registry.try_get<RigidBodyComponent>(entity);
            if (body == nullptr || !body->body.valid() ||
                body->motion != physics::MotionType::Dynamic) {
                if (vehicle->vehicle.valid()) {
                    world_.destroy_vehicle(vehicle->vehicle);
                    vehicle->vehicle = physics::kInvalidVehicle;
                }
                vehicle->state = {};
                vehicle->wheel_count = 0;
                return;
            }

            // A recycled body handle invalidates the old constraint; rebuild
            // on the next flush rather than using a stale body pointer.
            if (vehicle->vehicle.valid() && vehicle->settings.body != body->body) {
                world_.destroy_vehicle(vehicle->vehicle);
                vehicle->vehicle = physics::kInvalidVehicle;
            }
            if (!vehicle->vehicle.valid()) {
                vehicle->settings.body = body->body;
                vehicle->settings.user_data = static_cast<u64>(entity);
                vehicle->vehicle = world_.create_vehicle(vehicle->settings);
            }
            if (vehicle->vehicle.valid()) {
                world_.set_vehicle_input(vehicle->vehicle, vehicle->input);
            }
        }
    });

    // Second pass: joints need both body handles, which the first pass has
    // already allocated. A stale handle (load/remap or a recycled body) forces
    // a rebuild; the old constraint is destroyed at the next step boundary.
    registry.each_entity([&](Entity entity) {
        JointComponent* component = registry.try_get<JointComponent>(entity);
        if (component == nullptr) {
            return;
        }

        physics::BodyHandle body_a{};
        if (component->body_a == kInvalidEntity ||
            !resolve_body_handle(registry, component->body_a, body_a)) {
            if (component->joint.valid()) {
                world_.destroy_joint(component->joint);
                component->joint = physics::kInvalidJoint;
            }
            return;
        }

        physics::BodyHandle body_b{};
        if (component->body_b != kInvalidEntity &&
            !resolve_body_handle(registry, component->body_b, body_b)) {
            if (component->joint.valid()) {
                world_.destroy_joint(component->joint);
                component->joint = physics::kInvalidJoint;
            }
            return;
        }

        const bool handles_changed = !component->joint.valid() || component->settings.body_a != body_a ||
                                     component->settings.body_b != body_b;
        if (!handles_changed) {
            return;
        }

        if (component->joint.valid()) {
            world_.destroy_joint(component->joint);
        }

        physics::JointDesc desc = component->settings;
        desc.body_a = body_a;
        desc.body_b = body_b;
        desc.user_data = static_cast<u64>(entity);
        component->joint = world_.create_joint(desc);
        component->settings.body_a = body_a;
        component->settings.body_b = body_b;
        component->settings.user_data = desc.user_data;
    });
}

void PhysicsSyncSystem::sync_out(Scene& scene) {
    Registry& registry = scene.registry();
    TransformSystem& transforms = scene.transforms();

    // Bodies are iterated through the physics slot array, not a hash map.
    const u32 slot_count = world_.body_slot_count();
    for (u32 slot = 0; slot < slot_count; ++slot) {
        const physics::BodyHandle handle = world_.body_handle_at(slot);
        if (!handle.valid()) {
            continue;
        }

        // Destruction-owned debris is not an ECS entity and must survive the
        // stale-entity sweep. DestructionSystem removes it by budget/age.
        if (physics::is_debris_user_data(world_.body_user_data(handle))) {
            continue;
        }

        const Entity entity = static_cast<Entity>(world_.body_user_data(handle));
        if (!registry.valid(entity) || !registry.has<RigidBodyComponent>(entity) ||
            !registry.has<TransformComponent>(entity)) {
            world_.destroy_body(handle);
            continue;
        }

        RigidBodyComponent& body = registry.get<RigidBodyComponent>(entity);
        if (body.motion == physics::MotionType::Static) {
            continue;
        }

        const physics::BodyState state = world_.get_body_state(handle);
        if (!state.active) {
            // No sleep drift: a sleeping body interpolates to itself.
            body.prev_position = state.position;
            body.curr_position = state.position;
            body.prev_rotation = state.rotation;
            body.curr_rotation = state.rotation;
        } else {
            body.curr_position = state.position;
            body.curr_rotation = state.rotation;
        }

        TransformComponent& transform = registry.get<TransformComponent>(entity);
        transforms.set_local(entity, state.position, state.rotation, transform.local.scale);
    }

    const u32 joint_slots = world_.joint_slot_count();
    for (u32 slot = 0; slot < joint_slots; ++slot) {
        const physics::JointHandle handle = world_.joint_handle_at(slot);
        if (!handle.valid()) {
            continue;
        }

        const Entity entity = static_cast<Entity>(world_.joint_user_data(handle));
        if (!registry.valid(entity) || !registry.has<JointComponent>(entity)) {
            world_.destroy_joint(handle);
            continue;
        }

        if (registry.get<JointComponent>(entity).joint != handle) {
            world_.destroy_joint(handle);
        }
    }

    const u32 character_slots = world_.character_slot_count();
    for (u32 slot = 0; slot < character_slots; ++slot) {
        const physics::CharacterHandle handle = world_.character_handle_at(slot);
        if (!handle.valid()) {
            continue;
        }

        const Entity entity = static_cast<Entity>(world_.character_user_data(handle));
        if (!registry.valid(entity) || !registry.has<CharacterComponent>(entity) ||
            !registry.has<TransformComponent>(entity)) {
            world_.destroy_character(handle);
            continue;
        }

        CharacterComponent& character = registry.get<CharacterComponent>(entity);
        const physics::CharacterState state = world_.get_character_state(handle);
        character.on_ground = state.on_ground;
        character.on_steep_ground = state.on_steep_ground;

        TransformComponent& transform = registry.get<TransformComponent>(entity);
        transforms.set_local(entity, state.position, state.rotation, transform.local.scale);
    }

    const u32 vehicle_slots = world_.vehicle_slot_count();
    for (u32 slot = 0; slot < vehicle_slots; ++slot) {
        const physics::VehicleHandle handle = world_.vehicle_handle_at(slot);
        if (!handle.valid()) {
            continue;
        }

        const Entity entity = static_cast<Entity>(world_.vehicle_user_data(handle));
        if (!registry.valid(entity) || !registry.has<VehicleComponent>(entity) ||
            !registry.has<RigidBodyComponent>(entity)) {
            world_.destroy_vehicle(handle);
            continue;
        }

        VehicleComponent& vehicle = registry.get<VehicleComponent>(entity);
        if (vehicle.vehicle != handle) {
            world_.destroy_vehicle(handle);
            continue;
        }

        vehicle.state = world_.get_vehicle_state(handle);
        vehicle.wheel_count = std::min(vehicle.state.wheel_count, physics::kMaxVehicleWheels);
        for (u32 wheel = 0; wheel < vehicle.wheel_count; ++wheel) {
            if (!world_.get_wheel_state(handle, wheel, vehicle.wheels[wheel])) {
                vehicle.wheels[wheel] = {};
            }
        }
    }
}

} // namespace whale
