#pragma once

#include "Layers.h"
#include "ShapeFactory.h"
#include "whale/core/Array.h"
#include "whale/core/Log.h"
#include "whale/physics/PhysicsWorld.h"

#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyActivationListener.h>
#include <Jolt/Physics/Body/BodyID.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/Shape/SubShapeIDPair.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Constraints/Constraint.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Vehicle/VehicleCollisionTester.h>
#include <Jolt/Physics/Vehicle/VehicleConstraint.h>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace whale::physics {

void acquire_jolt_bootstrap();
void release_jolt_bootstrap();

namespace detail {

inline JPH::Vec3 to_jolt(const Vec3& value) {
    return {value.x, value.y, value.z};
}
inline JPH::RVec3 to_jolt_r(const Vec3& value) {
    return JPH::RVec3(value.x, value.y, value.z);
}
inline JPH::Quat to_jolt(const Quat& value) {
    return JPH::Quat(value.x, value.y, value.z, value.w);
}

inline Vec3 from_jolt(JPH::Vec3Arg value) {
    return {value.GetX(), value.GetY(), value.GetZ()};
}
inline Quat from_jolt(JPH::QuatArg value) {
    return {value.GetX(), value.GetY(), value.GetZ(), value.GetW()};
}

inline JPH::EMotionType to_jolt(MotionType type) {
    switch (type) {
    case MotionType::Static:
        return JPH::EMotionType::Static;
    case MotionType::Kinematic:
        return JPH::EMotionType::Kinematic;
    case MotionType::Dynamic:
        return JPH::EMotionType::Dynamic;
    }
    return JPH::EMotionType::Static;
}

inline MotionType from_jolt(JPH::EMotionType type) {
    switch (type) {
    case JPH::EMotionType::Static:
        return MotionType::Static;
    case JPH::EMotionType::Kinematic:
        return MotionType::Kinematic;
    case JPH::EMotionType::Dynamic:
        return MotionType::Dynamic;
    }
    return MotionType::Static;
}

inline u32 next_generation(u32 generation) noexcept {
    ++generation;
    return generation == 0 ? 1u : generation;
}

} // namespace detail

// Runs on Jolt worker threads. Only touches mutex-protected queues.
class ContactQueue final : public JPH::ContactListener {
public:
    void OnContactAdded(const JPH::Body& body1, const JPH::Body& body2, const JPH::ContactManifold& manifold,
                        JPH::ContactSettings& settings) override;
    void OnContactRemoved(const JPH::SubShapeIDPair& pair) override;

    [[nodiscard]] Array<ContactEvent> drain();

private:
    static u64 pair_key(const JPH::BodyID& a, const JPH::BodyID& b) noexcept;

    struct ActivePair {
        u64 body_key = 0;
        u64 user_a = 0;
        u64 user_b = 0;
    };

    std::mutex mutex_;
    Array<ContactEvent> events_;
    // Keyed by body/sub-shape pair because Jolt removes contacts one sub-shape
    // pair at a time. The value caches the canonical user data for the removal
    // callback, which cannot read the bodies.
    std::unordered_map<JPH::SubShapeIDPair, ActivePair> active_pairs_;
    // Body pair -> index into the current (not yet drained) events_ batch. Cleared
    // by drain(), so a later Added never indexes a stale event.
    std::unordered_map<u64, u32> batch_events_;
};

class ActivationQueue final : public JPH::BodyActivationListener {
public:
    void OnBodyActivated(const JPH::BodyID&, JPH::uint64 user_data) override;
    void OnBodyDeactivated(const JPH::BodyID&, JPH::uint64 user_data) override;

    [[nodiscard]] Array<ActivationEvent> drain();

private:
    std::mutex mutex_;
    Array<ActivationEvent> events_;
};

// An impulse submitted before the Jolt body exists (the deferred create has not
// been flushed yet). It is replayed immediately after CreateBody() so callers can
// kick a body in the same tick it was queued.
struct PendingImpulse {
    Vec3 impulse{};
    Vec3 point{};
    bool at_point = false;
};

struct BodySlot {
    u32 generation = 0;
    bool alive = false;
    bool pending_create = false;
    bool has_body = false;
    bool pending_destroy = false;
    BodyDesc desc;
    JPH::BodyID id;
    Array<PendingImpulse> pending_impulses;
    // Assigned lazily when a joint with collide_connected=false needs a
    // collision subgroup. kInvalidCollisionSubgroup means "not assigned".
    u32 collision_subgroup = 0xFFFFFFFFu;
};

struct CharacterSlot {
    u32 generation = 0;
    bool alive = false;
    CharacterDesc desc;
    JPH::Ref<JPH::CharacterVirtual> character;
    Vec3 desired_velocity{};
    bool want_jump = false;
};

struct JointSlot {
    u32 generation = 0;
    bool alive = false;
    bool pending_create = false;
    bool pending_destroy = false;
    bool has_constraint = false;
    bool broken = false;
    JointDesc desc;
    JPH::Ref<JPH::Constraint> constraint;
    // Non-zero when this joint disabled a collision subgroup pair. The pair
    // is (low subgroup << 32) | high subgroup.
    u64 collision_pair = 0;
    f32 linear_impulse = 0.0f;
    f32 angular_impulse = 0.0f;
    f32 force = 0.0f;
    f32 torque = 0.0f;
};

struct VehicleSlot {
    u32 generation = 0;
    bool alive = false;
    bool pending_create = false;
    bool pending_destroy = false;
    bool has_constraint = false;
    VehicleDesc desc;
    VehicleInput input;
    JPH::Ref<JPH::VehicleConstraint> constraint;
    // Kept alive for as long as the constraint references it.
    JPH::RefConst<JPH::VehicleCollisionTester> tester;
};

struct PhysicsWorld::Impl {
    explicit Impl(const PhysicsConfig& in_config);
    ~Impl() = default;
    [[nodiscard]] BodySlot* body_slot(BodyHandle handle) noexcept;
    [[nodiscard]] const BodySlot* body_slot(BodyHandle handle) const noexcept;
    [[nodiscard]] CharacterSlot* character_slot(CharacterHandle handle) noexcept;
    [[nodiscard]] const CharacterSlot* character_slot(CharacterHandle handle) const noexcept;
    [[nodiscard]] JointSlot* joint_slot(JointHandle handle) noexcept;
    [[nodiscard]] const JointSlot* joint_slot(JointHandle handle) const noexcept;
    [[nodiscard]] VehicleSlot* vehicle_slot(VehicleHandle handle) noexcept;
    [[nodiscard]] const VehicleSlot* vehicle_slot(VehicleHandle handle) const noexcept;

    void free_body_slot(BodyHandle handle, u32 index);
    void free_joint_slot(JointHandle handle, u32 index);
    void free_vehicle_slot(VehicleHandle handle, u32 index);

    [[nodiscard]] JPH::BodyInterface& bodies() noexcept { return system.GetBodyInterface(); }
    [[nodiscard]] const JPH::BodyInterface& bodies() const noexcept { return system.GetBodyInterface(); }

    PhysicsConfig config;
    PhysicsLayers layers;
    JPH::TempAllocatorImpl temp_allocator;
    JPH::JobSystemThreadPool jobs;
    ContactQueue contacts;
    ActivationQueue activations;
    JPH::PhysicsSystem system;
    ShapeFactory shapes;

    Array<BodySlot> body_slots;
    Array<u32> free_body_slots;
    u32 alive_body_slots = 0;
    u32 physical_body_count = 0;

    Array<CharacterSlot> character_slots;
    Array<u32> free_character_slots;
    u32 character_count = 0;
    // Total ExtendedUpdate calls made by the character motor. A test asserts
    // that sub-stepping engages when a character moves further than the
    // configured per-move distance.
    u64 character_substep_count = 0;

    Array<JointSlot> joint_slots;
    Array<u32> free_joint_slots;
    u32 alive_joint_slots = 0;
    u32 physical_joint_count = 0;

    Array<VehicleSlot> vehicle_slots;
    Array<u32> free_vehicle_slots;
    u32 alive_vehicle_slots = 0;
    u32 physical_vehicle_count = 0;

    // Shared collision filter for joints that request collide_connected=false.
    // Created on first use; each participating body gets one subgroup.
    JPH::Ref<JPH::GroupFilterTable> joint_collision_filter;
    Array<u32> free_collision_subgroups;
    bool collision_filter_initialized = false;
    std::unordered_map<u64, u32> collision_pair_refs;

    u64 step_count = 0;
};

// Character motor shared by update_character() and update_characters().
void simulate_character(PhysicsWorld::Impl& impl, CharacterSlot& slot, f32 fixed_dt);

// Joint helpers (Joints.cpp).
[[nodiscard]] bool create_joint_constraint(PhysicsWorld::Impl& impl, JointSlot& slot);
void destroy_joint_constraint(PhysicsWorld::Impl& impl, JointSlot& slot);
void release_body_collision_subgroup(PhysicsWorld::Impl& impl, BodySlot& slot);
void apply_joint_motor(JointSlot& slot, const JointMotorSettings& motor);
void apply_joint_limits(JointSlot& slot, bool enabled, f32 limit_min, f32 limit_max);
void update_joint_impulses(PhysicsWorld::Impl& impl, JointSlot& slot);
[[nodiscard]] f32 joint_primary_value(const PhysicsWorld::Impl& impl, const JointSlot& slot);

// Vehicle helpers (Vehicle.cpp).
[[nodiscard]] bool create_vehicle_constraint(PhysicsWorld::Impl& impl, VehicleSlot& slot);
void destroy_vehicle_constraint(PhysicsWorld::Impl& impl, VehicleSlot& slot);

} // namespace whale::physics
