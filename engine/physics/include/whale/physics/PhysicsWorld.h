#pragma once

#include "whale/core/Config.h"
#include "whale/physics/PhysicsConfig.h"
#include "whale/physics/PhysicsTypes.h"

#include <memory>
#include <string>

namespace whale::physics {

// Pair matrix used by Jolt and by the query filters.
[[nodiscard]] bool layers_collide(Layer a, Layer b) noexcept;

// ---- Opt-in stale-handle diagnostics ------------------------------------


// reports a rejected spatial-partition handle as `Handle(%u), Index(%u)`;
// Whale's handles are 64-bit, so the encoded value is printed with %llu but the
// diagnostic still carries both the handle value and its slot index.
using StaleHandleObserver = void (*)(void* user_data, u64 handle_bits, u32 index);

// Sentinel returned by last_rejected_handle_index() when nothing was rejected.
inline constexpr u32 kNoRejectedHandleIndex = 0xFFFFFFFFu;

[[nodiscard]] u64 encode_body_handle_bits(BodyHandle handle) noexcept;
[[nodiscard]] u64 encode_character_handle_bits(CharacterHandle handle) noexcept;
[[nodiscard]] std::string format_stale_handle_diagnostic(u64 handle_bits, u32 index);

// A deterministic, single-world Jolt wrapper.
//
// All mutation happens on the simulation thread. Bodies are created and
// destroyed through a deferred queue flushed at step boundaries so a gameplay
// callback can never invalidate Jolt state in the middle of Update().
//
// Creation order is sorted by BodyDesc::user_data (then slot index), which
// makes batch loading and replay reproducible. Queries run between steps.
class PhysicsWorld {
public:
    [[nodiscard]] static std::unique_ptr<PhysicsWorld> create(const PhysicsConfig& config = {});
    ~PhysicsWorld();

    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;
    PhysicsWorld(PhysicsWorld&&) = delete;
    PhysicsWorld& operator=(PhysicsWorld&&) = delete;

    [[nodiscard]] const PhysicsConfig& config() const noexcept;

 // ---- Deferred lifecycle ---------------------------------------------
 // Returns a live handle immediately. The Jolt body appears after
 // flush_before_step()/step() and the handle is invalid as soon as
 // destroy_body() is called; the Jolt body disappears after the step.
    [[nodiscard]] BodyHandle create_body(const BodyDesc& desc);
    void destroy_body(BodyHandle handle);
    [[nodiscard]] bool body_alive(BodyHandle handle) const noexcept;
    [[nodiscard]] u32 body_count() const noexcept;

 // ---- Deferred joint lifecycle ---------------------------------------
 // Joints are created after their bodies during flush_before_step(). A
 // handle is valid immediately but the Jolt constraint appears only after
 // the flush. Destroying either body destroys every attached joint.
    [[nodiscard]] JointHandle create_joint(const JointDesc& desc);
    void destroy_joint(JointHandle handle);
    [[nodiscard]] bool joint_alive(JointHandle handle) const noexcept;
    [[nodiscard]] u32 joint_count() const noexcept;

    void flush_before_step();
    void flush_after_step();

 // ---- Stepping -------------------------------------------------------
 // update() advances only PhysicsSystem::Update. update_characters()
 // advances every live CharacterVirtual using its desired velocity.
 // step() is the convenience path used by tests and simple tools.
    void update(f32 fixed_dt);
    void update_characters(f32 fixed_dt);
    void step(f32 fixed_dt);

    [[nodiscard]] u64 step_count() const noexcept;

 // Load-time only. Never call once per frame.
    void optimize_broadphase();

 // ---- Body access ----------------------------------------------------
    [[nodiscard]] BodyState get_body_state(BodyHandle handle) const;
    [[nodiscard]] u64 body_user_data(BodyHandle handle) const noexcept;
    [[nodiscard]] u32 body_slot_count() const noexcept;
    [[nodiscard]] BodyHandle body_handle_at(u32 slot) const noexcept;

 // ---- Stale-handle diagnostics (opt-in) ------------------------------
 // Both hooks are null/no-op by default; installing one never changes the
 // result of an existing by-value call. The observer receives the encoded
 // (generation << 32 | index) handle and the slot index of any lookup whose
 // index or generation does not resolve. last_rejected_handle_index() reads
 // the index most recently rejected by either body or character lookup.
    void set_stale_handle_observer(StaleHandleObserver observer, void* user_data = nullptr) noexcept;
    [[nodiscard]] u32 last_rejected_handle_index() const noexcept;

    void set_body_position(BodyHandle handle, const Vec3& position, const Quat& rotation, bool activate);
    void set_body_linear_velocity(BodyHandle handle, const Vec3& velocity);
    void set_body_angular_velocity(BodyHandle handle, const Vec3& velocity);
    void set_body_motion_type(BodyHandle handle, MotionType motion);
    void set_body_layer(BodyHandle handle, Layer layer);
    void set_body_friction(BodyHandle handle, f32 friction);
    void set_body_restitution(BodyHandle handle, f32 restitution);
    void set_body_gravity_factor(BodyHandle handle, f32 factor);
    void activate_body(BodyHandle handle);
    void move_kinematic(BodyHandle handle, const Vec3& position, const Quat& rotation, f32 delta_time);
 // By-reference variant for callers that keep handles across destroyed
 // bodies. A stale/invalid handle is replaced with kInvalidBody and false is
 // returned (no assert); the by-value move_kinematic() above is unchanged.
    bool move_kinematic_checked(BodyHandle& handle, const Vec3& position, const Quat& rotation, f32 delta_time);
    void add_linear_impulse(BodyHandle handle, const Vec3& impulse);
 // World-space impulse applied at `world_point`; the lever arm creates
 // angular velocity in addition to the linear kick.
    void add_impulse_at_point(BodyHandle handle, const Vec3& impulse, const Vec3& world_point);
    void add_force(BodyHandle handle, const Vec3& force);

 // ---- Opt-in sleeping-body wake guard ---------------------------------
 // from, fields must
 // wake sleeping particles before a force/torque reaches them while leaving
 // untouched particles asleep. Whale has no `WakeParticle`: the Jolt
 // counterpart is `BodyInterface::ActivateBody()` (already used by
 // `set_vehicle_input()`). The the reference disabled/dynamic check maps to a resolved
 // Jolt body with MotionType::Dynamic; an unresolved/stale handle, a static
 // or kinematic body, and an exactly-zero vector are all refused while the
 // guard is on. The switch is process-wide and OFF by default so the legacy
 // call sites below remain byte-identical.
    struct WakeBeforeForceStats {
        u64 wake_before_force = 0;
        u64 zero_force_skipped = 0;
        u64 non_dynamic_skipped = 0;
    };

    static void set_wake_before_force_enabled(bool enabled) noexcept;
    [[nodiscard]] static bool wake_before_force_enabled() noexcept;
 // Snapshot/reset for diagnostics. A wake is counted only when the target
 // body was actually asleep before the explicit activation.
    [[nodiscard]] static WakeBeforeForceStats wake_before_force_stats() noexcept;
    static void reset_wake_before_force_stats() noexcept;

 // Immediately puts a dynamic body to sleep. No-op for static/kinematic
 // bodies or a handle that has no Jolt body yet.
    void deactivate_body(BodyHandle handle);

    void set_gravity(const Vec3& gravity);
    [[nodiscard]] Vec3 gravity() const;

 // ---- Joint access ---------------------------------------------------
 // Runtime motor/limit updates are applied immediately to the Jolt
 // constraint when it exists and cached for deferred creation otherwise.
    void set_joint_motor(JointHandle handle, const JointMotorSettings& motor);
    void set_joint_limits(JointHandle handle, bool enabled, f32 limit_min, f32 limit_max);
    void set_joint_enabled(JointHandle handle, bool enabled);
    void set_joint_break_thresholds(JointHandle handle, f32 break_force, f32 break_torque);

    [[nodiscard]] JointState get_joint_state(JointHandle handle) const;
    [[nodiscard]] u64 joint_user_data(JointHandle handle) const noexcept;
    [[nodiscard]] u32 joint_slot_count() const noexcept;
    [[nodiscard]] JointHandle joint_handle_at(u32 slot) const noexcept;

 // ---- Geometry registry ---------------------------------------------
 // Shapes are cached by type and quantized dimensions. Convex hulls and
 // meshes copy their data; the caller keeps ownership of the input.
    [[nodiscard]] u64 register_convex_hull(const Vec3* points, u32 point_count);
    [[nodiscard]] u64 register_mesh(const Vec3* vertices, u32 vertex_count, const u32* indices,
                                    u32 triangle_count);
    void release_geometry(u64 geometry);

 // Number of live registered geometry entries (hulls and meshes).
    [[nodiscard]] u32 geometry_count() const noexcept;

 // ---- Queries (between fixed steps, simulation thread) ---------------
    [[nodiscard]] bool raycast(const Vec3& origin, const Vec3& direction, f32 max_distance,
                               const QueryFilter& filter, RayHit& out_hit) const;
 //
 // `scale` is the scale of the QUERY TRANSFORM, not of any body. equivalent
 // had the rigid-body shape queries ignore it, so a query
 // for a collider whose owner had been resized since the shape was built answered
 // for the old size. Whale passes the scale into the query shape: the shape is
 // rebuilt at the query scale with the same rules as a body's own scale
 // (`ShapeFactory` keys its cache on the scaled extents, so a resized query gets
 // the shape that size names rather than one cached at another size).
 //
 // Default `Vec3::one()`: the existing callers ask for the shape as authored and
 // get exactly the answer they got before. A non-finite or non-positive component
 // falls back to 1 for that axis, so a bad caller scale is refused rather than
 // silently querying a degenerate shape.
    [[nodiscard]] bool sweep(const ShapeDesc& shape, const Vec3& origin, const Quat& rotation,
                             const Vec3& direction, f32 max_distance, const QueryFilter& filter,
                             SweepHit& out_hit, const Vec3& scale = Vec3::one()) const;
    [[nodiscard]] Array<OverlapHit> overlap(const ShapeDesc& shape, const Vec3& origin,
                                            const Quat& rotation, const QueryFilter& filter,
                                            const Vec3& scale = Vec3::one()) const;

 // ---- Characters -----------------------------------------------------
    [[nodiscard]] CharacterHandle create_character(const CharacterDesc& desc, const Vec3& feet_position,
                                                   const Quat& rotation);
    void destroy_character(CharacterHandle handle);
    [[nodiscard]] bool character_alive(CharacterHandle handle) const noexcept;
    [[nodiscard]] u32 character_count() const noexcept;
 // Diagnostic: ExtendedUpdate calls since world creation. Moves are split
 // into sub-steps; see CharacterDesc::max_substep_distance.
    [[nodiscard]] u64 character_substep_count() const noexcept;

    void update_character(CharacterHandle handle, f32 fixed_dt, const Vec3& desired_velocity, bool want_jump);
    void set_character_input(CharacterHandle handle, const Vec3& desired_velocity, bool want_jump);
    void set_character_position(CharacterHandle handle, const Vec3& feet_position, const Quat& rotation);
    void set_character_velocity(CharacterHandle handle, const Vec3& velocity);
    [[nodiscard]] CharacterState get_character_state(CharacterHandle handle) const;

 // Dense character slot access for ECS writeback and stale-handle cleanup.
    [[nodiscard]] u32 character_slot_count() const noexcept;
    [[nodiscard]] CharacterHandle character_handle_at(u32 slot) const noexcept;
    [[nodiscard]] u64 character_user_data(CharacterHandle handle) const noexcept;

 // ---- Vehicles -------------------------------------------------------
 // A VehicleConstraint is created after its body at the next flush, like a
 // joint. Drive input is applied immediately but only read by Jolt during
 // the next step. State access is intended for the simulation thread
 // between fixed steps.
    [[nodiscard]] VehicleHandle create_vehicle(const VehicleDesc& desc);
    void destroy_vehicle(VehicleHandle handle);
    [[nodiscard]] bool vehicle_alive(VehicleHandle handle) const noexcept;
    [[nodiscard]] u32 vehicle_count() const noexcept;

    void set_vehicle_input(VehicleHandle handle, const VehicleInput& input);
    [[nodiscard]] VehicleState get_vehicle_state(VehicleHandle handle) const;
    [[nodiscard]] bool get_wheel_state(VehicleHandle handle, u32 wheel, WheelState& out) const;

 // Dense slot access for ECS writeback and stale-handle cleanup.
    [[nodiscard]] u32 vehicle_slot_count() const noexcept;
    [[nodiscard]] VehicleHandle vehicle_handle_at(u32 slot) const noexcept;
    [[nodiscard]] u64 vehicle_user_data(VehicleHandle handle) const noexcept;

 // ---- Debug draw -----------------------------------------------------
 // Fills a neutral line list. Shapes, bounds, velocities and character
 // capsules are produced without touching a renderer or an RHI.
    void debug_draw(DebugLineList& out_lines, const DebugDrawOptions& options = {});

 // ---- Event queues (drained after Update) ----------------------------
    [[nodiscard]] Array<ContactEvent> take_contact_events();
    [[nodiscard]] Array<ActivationEvent> take_activation_events();

 // Opaque implementation state. Public only so internal translation units
 // can share it; it is not part of the caller-facing API.
    struct Impl;

private:
    explicit PhysicsWorld(const PhysicsConfig& config);
    std::unique_ptr<Impl> impl_;
};

} // namespace whale::physics
