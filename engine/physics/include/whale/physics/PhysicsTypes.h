#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"

#include <limits>

namespace whale::physics {

// Opaque, 64-bit body handle: 32-bit slot index plus a 32-bit generation.
// Generation 0 is reserved for "never lived", so the all-zero value is invalid.
struct BodyHandle {
    u32 index = 0;
    u32 generation = 0;

    [[nodiscard]] constexpr bool valid() const noexcept { return generation != 0; }

    friend constexpr bool operator==(const BodyHandle&, const BodyHandle&) = default;
};

inline constexpr BodyHandle kInvalidBody{};

struct CharacterHandle {
    u32 index = 0;
    u32 generation = 0;

    [[nodiscard]] constexpr bool valid() const noexcept { return generation != 0; }

    friend constexpr bool operator==(const CharacterHandle&, const CharacterHandle&) = default;
};

inline constexpr CharacterHandle kInvalidCharacter{};

// Joints use the same slot/generation scheme as bodies and characters.
struct JointHandle {
    u32 index = 0;
    u32 generation = 0;

    [[nodiscard]] constexpr bool valid() const noexcept { return generation != 0; }

    friend constexpr bool operator==(const JointHandle&, const JointHandle&) = default;
};

inline constexpr JointHandle kInvalidJoint{};

// Wheeled vehicles are not joints: Jolt models them as a Constraint that is
// also a PhysicsStepListener. They get their own handle namespace so a joint
// handle can never be mistaken for a vehicle handle.
struct VehicleHandle {
    u32 index = 0;
    u32 generation = 0;

    [[nodiscard]] constexpr bool valid() const noexcept { return generation != 0; }

    friend constexpr bool operator==(const VehicleHandle&, const VehicleHandle&) = default;
};

inline constexpr VehicleHandle kInvalidVehicle{};

static_assert(sizeof(BodyHandle) == 8, "body handles are 64-bit");
static_assert(sizeof(CharacterHandle) == 8, "character handles are 64-bit");
static_assert(sizeof(JointHandle) == 8, "joint handles are 64-bit");
static_assert(sizeof(VehicleHandle) == 8, "vehicle handles are 64-bit");

enum class MotionType : u8 { Static = 0, Kinematic = 1, Dynamic = 2 };

// Object layer values. They are also the bit positions used by LayerMask.
enum class Layer : u8 { Static = 0, Dynamic = 1, Character = 2, Sensor = 3, Debris = 4, Count = 5 };

inline constexpr u32 kLayerCount = static_cast<u32>(Layer::Count);

[[nodiscard]] constexpr u32 layer_bit(Layer layer) noexcept {
    return 1u << static_cast<u32>(layer);
}

struct LayerMask {
    u32 bits = 0;

    constexpr LayerMask() = default;
    constexpr explicit LayerMask(u32 value) : bits(value) {}

    [[nodiscard]] static constexpr LayerMask all() { return LayerMask{(1u << kLayerCount) - 1u}; }
    [[nodiscard]] static constexpr LayerMask of(Layer layer) { return LayerMask{layer_bit(layer)}; }

    [[nodiscard]] constexpr bool empty() const noexcept { return bits == 0; }
    [[nodiscard]] constexpr bool test(Layer layer) const noexcept { return (bits & layer_bit(layer)) != 0; }
    [[nodiscard]] constexpr bool contains_any(LayerMask other) const noexcept { return (bits & other.bits) != 0; }
    [[nodiscard]] constexpr bool any_moving() const noexcept {
        return (bits & (layer_bit(Layer::Dynamic) | layer_bit(Layer::Character) |
                        layer_bit(Layer::Sensor) | layer_bit(Layer::Debris))) != 0;
    }

    constexpr LayerMask& operator|=(LayerMask other) noexcept {
        bits |= other.bits;
        return *this;
    }
    constexpr LayerMask& operator&=(LayerMask other) noexcept {
        bits &= other.bits;
        return *this;
    }
    friend constexpr LayerMask operator|(LayerMask a, LayerMask b) noexcept { return LayerMask{a.bits | b.bits}; }
    friend constexpr LayerMask operator&(LayerMask a, LayerMask b) noexcept { return LayerMask{a.bits & b.bits}; }
};

inline constexpr LayerMask kDefaultQueryMask =
    LayerMask::of(Layer::Static) | LayerMask::of(Layer::Dynamic) | LayerMask::of(Layer::Character);

// Debris bodies are owned by DestructionSystem, not by an ECS entity. Their
// user data carries this bit so PhysicsSyncSystem can leave them alone while
// still keeping deterministic creation order (the bit sorts after entities).
inline constexpr u64 kDebrisUserDataBit = 1ull << 63;

[[nodiscard]] constexpr u64 make_debris_user_data(u64 serial) noexcept {
    return kDebrisUserDataBit | (serial & (kDebrisUserDataBit - 1ull));
}

[[nodiscard]] constexpr bool is_debris_user_data(u64 user_data) noexcept {
    return (user_data & kDebrisUserDataBit) != 0;
}

[[nodiscard]] constexpr u64 debris_user_data_serial(u64 user_data) noexcept {
    return user_data & (kDebrisUserDataBit - 1ull);
}

enum class ShapeType : u8 {
    Box = 0,
    Sphere = 1,
    Capsule = 2,
    ConvexHull = 3,
    Mesh = 4,
};

// Immutable, value-typed shape description shared between ECS and physics.
// Convex and mesh shapes refer to geometry registered on the owning
// PhysicsWorld; see register_convex_hull() and register_mesh().
struct ShapeDesc {
    ShapeType type = ShapeType::Box;

    Vec3 half_extents{0.5f, 0.5f, 0.5f};
    f32 radius = 0.5f;
    f32 half_height = 0.5f;

    // Bakes a collider offset into the shape so the body origin stays the
    // entity origin. Applied with RotatedTranslatedShape.
    Vec3 offset{};
    Quat rotation = Quat::identity();

    u64 geometry = 0;

    [[nodiscard]] static ShapeDesc box(const Vec3& half_extents) {
        ShapeDesc desc;
        desc.type = ShapeType::Box;
        desc.half_extents = half_extents;
        return desc;
    }
    [[nodiscard]] static ShapeDesc sphere(f32 radius) {
        ShapeDesc desc;
        desc.type = ShapeType::Sphere;
        desc.radius = radius;
        return desc;
    }
    // half_height is the cylinder half-height, not the total height.
    [[nodiscard]] static ShapeDesc capsule(f32 half_height, f32 radius) {
        ShapeDesc desc;
        desc.type = ShapeType::Capsule;
        desc.half_height = half_height;
        desc.radius = radius;
        return desc;
    }
    [[nodiscard]] static ShapeDesc convex(u64 geometry_id) {
        ShapeDesc desc;
        desc.type = ShapeType::ConvexHull;
        desc.geometry = geometry_id;
        return desc;
    }
    [[nodiscard]] static ShapeDesc mesh(u64 geometry_id) {
        ShapeDesc desc;
        desc.type = ShapeType::Mesh;
        desc.geometry = geometry_id;
        return desc;
    }
};

struct BodyDesc {
    ShapeDesc shape;
    MotionType motion = MotionType::Dynamic;
    Layer layer = Layer::Dynamic;

    Vec3 position{};
    Quat rotation = Quat::identity();
    Vec3 linear_velocity{};
    Vec3 angular_velocity{};

    // Game-side identity. M9 uses the packed Entity value, stored as u64.
    u64 user_data = 0;

    // Zero means "derive from shape density"; otherwise the inertia is scaled
    // to this mass.
    f32 mass = 0.0f;

    // Moves the centre of mass relative to the shape origin without moving the
    // geometry. Vehicles use a negative Y offset to resist rollover; zero
    // leaves the shape's own centre of mass untouched.
    Vec3 center_of_mass_offset{};
    f32 friction = 0.5f;
    f32 restitution = 0.0f;
    f32 linear_damping = 0.05f;
    f32 angular_damping = 0.05f;
    f32 gravity_factor = 1.0f;

    bool allow_sleep = true;
    bool ccd = false;
    bool sensor = false;
    bool allow_motion_change = false;
    bool enhanced_internal_edge_removal = true;
};

struct BodyState {
    Vec3 position{};
    Quat rotation = Quat::identity();
    Vec3 linear_velocity{};
    Vec3 angular_velocity{};
    MotionType motion = MotionType::Dynamic;
    f32 mass = 0.0f;
    bool active = false;
};

struct CharacterDesc {
    f32 radius = 0.3f;
    f32 half_height = 0.6f; // cylinder half-height; total height is 2 * (half_height + radius)
    f32 max_slope_deg = 50.0f;
    f32 step_height = 0.4f;

    f32 mass = 70.0f;
    f32 max_strength = 250.0f;
    f32 jump_speed = 5.5f;
    f32 gravity_scale = 1.0f;

    // A fixed step is split so each character move covers at most this many
    // metres. CharacterVirtual's sweep plus its iterative contact solve is
    // reliable for short spans; one long span (a moving platform's velocity
    // added to the input, a fast fall, a large fixed step) can skip a thin prop
    // or wall between the start and end contact sets. 0 disables sub-stepping.
    f32 max_substep_distance = 0.08f;
    u32 max_substeps = 8;

    // An inner rigid body gives the character presence in raycasts and stops
    // fast linear-cast props. Disable only when a cheaper proxy is acceptable.
    bool inner_body = true;
    Layer layer = Layer::Character;
    u64 user_data = 0;
};

enum class GroundState : u8 {
    OnGround = 0,
    OnSteepGround = 1,
    NotSupported = 2,
    InAir = 3,
};

struct CharacterState {
    Vec3 position{}; // feet position
    Quat rotation = Quat::identity();
    Vec3 linear_velocity{};
    Vec3 ground_normal{0.0f, 1.0f, 0.0f};
    Vec3 ground_velocity{};
    GroundState ground = GroundState::InAir;
    bool supported = false;
    bool on_ground = false;
    bool on_steep_ground = false;
};

enum class JointType : u8 {
    Fixed = 0,
    Point = 1,
    Hinge = 2,
    Slider = 3,
    Distance = 4,
    Cone = 5,
    SixDOF = 6,
    SwingTwist = 7,
};

enum class JointMotorMode : u8 { Off = 0, Velocity = 1, Position = 2, PositionAndVelocity = 3 };

// Motor limits <= 0 mean "unlimited" (Jolt's FLT_MAX default). The spring
// fields drive position motors; velocity motors ignore them.
struct JointMotorSettings {
    JointMotorMode mode = JointMotorMode::Off;
    f32 target_velocity = 0.0f; // rad/s for angular motors, m/s for linear motors
    f32 target_position = 0.0f; // rad for angular motors, m for linear motors
    f32 max_force = 0.0f;       // N, linear motors
    f32 max_torque = 0.0f;      // N m, angular motors
    f32 frequency = 2.0f;       // Hz
    f32 damping = 1.0f;         // damping ratio
};

// Joint description. Pivots and axes are in the local space of each body
// (body_a / body_b). When body_b is invalid the joint is anchored to the
// world and pivot_b / axis_b / normal_b are interpreted as world-space values.
//
// Fixed, hinge, slider, cone, six-DOF and swing-twist use axis_a/normal_a as
// the primary/secondary reference axes. Distance ignores axes. Slider limits
// are metres, hinge limits radians, distance limits metres, cone and swing
// limits radians.
struct JointDesc {
    JointType type = JointType::Fixed;
    BodyHandle body_a{};
    BodyHandle body_b{};

    Vec3 pivot_a{};
    Vec3 pivot_b{};
    Vec3 axis_a = Vec3::unit_x();
    Vec3 axis_b = Vec3::unit_x();
    Vec3 normal_a = Vec3::unit_y();
    Vec3 normal_b = Vec3::unit_y();

    bool limits = false;
    f32 limit_min = 0.0f;
    f32 limit_max = 0.0f;

    // Distance constraint range. -1 selects the current distance at creation.
    f32 min_distance = -1.0f;
    f32 max_distance = -1.0f;

    f32 half_cone_angle = 0.0f;

    // Swing-twist limits.
    f32 swing_normal_half_angle = 0.0f;
    f32 swing_plane_half_angle = 0.0f;
    f32 twist_min = 0.0f;
    f32 twist_max = 0.0f;

    // Primary-axis motor for hinge/slider. Six-DOF uses dof_motor[] instead.
    JointMotorSettings motor{};
    f32 max_friction_force = 0.0f;
    f32 max_friction_torque = 0.0f;

    // Six-DOF axes: translation X/Y/Z then rotation X/Y/Z. Defaults are free.
    f32 dof_limit_min[6] = {-std::numeric_limits<f32>::max(), -std::numeric_limits<f32>::max(),
                            -std::numeric_limits<f32>::max(), -std::numeric_limits<f32>::max(),
                            -std::numeric_limits<f32>::max(), -std::numeric_limits<f32>::max()};
    f32 dof_limit_max[6] = {std::numeric_limits<f32>::max(), std::numeric_limits<f32>::max(),
                            std::numeric_limits<f32>::max(), std::numeric_limits<f32>::max(),
                            std::numeric_limits<f32>::max(), std::numeric_limits<f32>::max()};
    JointMotorSettings dof_motor[6]{};
    f32 dof_friction[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};

    // When false, the two connected bodies should not collide. Collision
    // filtering is best-effort: see docs/joints.md for the entity cap.
    bool collide_connected = true;

    // Break thresholds in newtons / newton-metres. Zero disables breaking.
    f32 break_force = 0.0f;
    f32 break_torque = 0.0f;

    u64 user_data = 0;
};

struct JointState {
    JointType type = JointType::Fixed;
    bool alive = false;
    bool enabled = true;
    bool broken = false;

    // Hinge: angle in radians. Slider/distance: position along the axis or
    // current distance in metres. Other joint types report 0.
    f32 value = 0.0f;

    // Magnitude of the constraint impulse applied during the last step.
    f32 linear_impulse = 0.0f;
    f32 angular_impulse = 0.0f;

    // Impulse divided by the fixed timestep, for break-threshold evaluation.
    f32 force = 0.0f;
    f32 torque = 0.0f;
};

// ---- Wheeled vehicles ---------------------------------------------------
//
// A vehicle is a Jolt VehicleConstraint attached to one dynamic body. The
// recommended wheel order is front-left, front-right, rear-left, rear-right;
// differentials and anti-roll bars refer to indices in VehicleDesc::wheels.
// Vectors are in body-local space and follow the engine convention:
// +Y up, -Z forward, +X right.

struct WheelDesc {
    Vec3 position{};                              // suspension attachment point
    Vec3 suspension_direction{0.0f, -1.0f, 0.0f}; // points down
    Vec3 steering_axis{0.0f, 1.0f, 0.0f};         // points up
    Vec3 wheel_up{0.0f, 1.0f, 0.0f};
    Vec3 wheel_forward{0.0f, 0.0f, -1.0f}; // engine -Z forward

    f32 radius = 0.35f;
    f32 width = 0.24f;
    f32 suspension_min_length = 0.16f;
    f32 suspension_max_length = 0.42f;
    f32 suspension_preload = 0.0f;
    f32 suspension_frequency = 2.1f; // Hz
    f32 suspension_damping = 0.85f;  // damping ratio

    f32 max_steer_angle_deg = 0.0f; // zero for fixed (rear) wheels
    f32 inertia = 1.2f;             // kg m^2
    f32 angular_damping = 0.15f;
    f32 max_brake_torque = 2200.0f; // N m
    f32 max_hand_brake_torque = 0.0f;

    // Jolt is more stable when suspension and traction forces are applied at a
    // fixed point instead of the moving contact point.
    bool fixed_force_point = true;
};

struct VehicleEngineDesc {
    f32 max_torque = 620.0f; // N m
    f32 min_rpm = 900.0f;
    f32 max_rpm = 7200.0f;
    f32 inertia = 0.45f; // kg m^2
    f32 angular_damping = 0.2f;
};

struct VehicleTransmissionDesc {
    bool automatic = true;
    // First gear first. Reverse is a separate ratio, as in Jolt.
    f32 gear_ratios[6] = {3.10f, 2.05f, 1.48f, 1.12f, 0.88f, 0.0f};
    u32 gear_count = 5;
    f32 reverse_gear_ratio = -3.20f;
    f32 switch_time = 0.32f;
    f32 clutch_release_time = 0.18f;
    f32 switch_latency = 0.22f;
    f32 shift_up_rpm = 6400.0f;
    f32 shift_down_rpm = 2600.0f;
    f32 clutch_strength = 18.0f;
};

struct VehicleDifferentialDesc {
    i32 left_wheel = 0;
    i32 right_wheel = 1;
    f32 ratio = 3.60f; // gearbox-to-wheel ratio
    f32 left_right_split = 0.5f;
    f32 limited_slip_ratio = 1.4f;
    f32 engine_torque_ratio = 1.0f;
};

struct VehicleDesc {
    // Dynamic body that owns the vehicle. It must be live before the vehicle
    // is created; PhysicsWorld defers creation to the next flush otherwise.
    BodyHandle body{};

    Vec3 up{0.0f, 1.0f, 0.0f};
    Vec3 forward{0.0f, 0.0f, -1.0f};
    f32 max_pitch_roll_angle_deg = 60.0f;

    Array<WheelDesc> wheels;
    VehicleEngineDesc engine;
    VehicleTransmissionDesc transmission;
    // Empty means "derive from the wheel list": two differentials for a
    // four-wheel-drive layout, otherwise a single rear differential.
    Array<VehicleDifferentialDesc> differentials;
    bool four_wheel_drive = true;

    bool anti_roll_bars = true;
    f32 anti_roll_stiffness = 2600.0f;

    // Wheel contact tests. Ray tests are cheapest; a sphere cast behaves
    // better on steps and thin geometry.
    bool sphere_cast = false;
    f32 sphere_cast_radius = 0.12f;
    f32 max_slope_deg = 80.0f;
    Layer wheel_layer = Layer::Dynamic;

    // Multiplies the combined tire friction against the ground. Racing tires
    // and downforce can exceed 1; 1 matches Jolt's stock behavior.
    f32 grip_scale = 1.0f;

    // Jolt 5.x expects the longitudinal tire impulse to be scaled by
    // PhysicsSettings::mNumVelocitySteps (10 here) to preserve its stock
    // vehicle behavior. Override only with a matching solver configuration.
    f32 longitudinal_impulse_scale = 10.0f;
    f32 lateral_impulse_scale = 1.0f;

    u64 user_data = 0;
};

struct VehicleInput {
    f32 forward = 0.0f; // -1..1, reverse is negative
    f32 right = 0.0f;   // -1..1, positive steers right
    f32 brake = 0.0f;   // 0..1
    f32 hand_brake = 0.0f;
};

struct WheelState {
    f32 rotation_angle = 0.0f; // radians
    f32 steer_angle = 0.0f;    // radians, positive left
    f32 angular_velocity = 0.0f;
    f32 suspension_length = 0.0f;
    bool has_contact = false;
    Vec3 contact_position{};
    Vec3 contact_normal{0.0f, 1.0f, 0.0f};
};

// Upper bound used by value-typed ECS components that mirror wheel state.
inline constexpr u32 kMaxVehicleWheels = 8;

struct VehicleState {
    bool alive = false;
    f32 engine_rpm = 0.0f;
    i32 gear = 0;     // -1 reverse, 0 neutral, 1..n forward
    f32 speed = 0.0f; // metres/second along body-local forward
    f32 wheel_speed_at_clutch = 0.0f;
    u32 wheel_count = 0;
};

// Starting point for gameplay code and tests: a 900 kg, four-wheel-drive
// buggy that reaches 30 m/s on flat ground. Both helpers are pure; the caller
// fills in the spawn transform and any tuning.
[[nodiscard]] BodyDesc default_vehicle_body();
[[nodiscard]] VehicleDesc default_wheeled_vehicle();

struct QueryFilter {
    LayerMask mask = kDefaultQueryMask;
    // Body user data to ignore. Character sweeps pass the character's own
    // user data so they do not hit their inner body; vehicle chase cameras
    // ignore both the player and the vehicle they follow.
    u64 ignore_user_data = 0;
    u64 ignore_user_data_b = 0;
    bool include_sensors = false;
    bool back_faces = false;
};

struct RayHit {
    u64 user_data = 0;
    Vec3 point{};
    Vec3 normal{};
    f32 fraction = 0.0f;
};

struct SweepHit {
    u64 user_data = 0;
    Vec3 point{};
    Vec3 normal{};
    f32 fraction = 0.0f;
};

struct OverlapHit {
    u64 user_data = 0;
    Vec3 contact_point{};
};

// Neutral debug line output. No renderer or platform types are involved; a
// renderer can upload this list as-is in a later milestone.
struct DebugLine {
    Vec3 from{};
    Vec3 to{};
    u32 rgba = 0xFFFFFFFFu;
};

class DebugLineList {
public:
    void clear() noexcept { lines_.clear(); }
    void add_line(const Vec3& from, const Vec3& to, u32 rgba) { lines_.push_back(DebugLine{from, to, rgba}); }

    [[nodiscard]] usize size() const noexcept { return lines_.size(); }
    [[nodiscard]] bool empty() const noexcept { return lines_.empty(); }
    [[nodiscard]] const DebugLine& operator[](usize index) const { return lines_[index]; }
    [[nodiscard]] const Array<DebugLine>& lines() const noexcept { return lines_; }

private:
    Array<DebugLine> lines_;
};

struct DebugDrawOptions {
    bool bodies = true;
    bool bounds = false;
    bool velocity = false;
    bool characters = true;
};

enum class ContactPhase : u8 { Added = 0, Removed = 1 };

// Contact begin/exit notification plus the strongest manifold's impact data.
//
// `user_a`/`user_b` are canonicalized so `user_a <= user_b`; `normal` points
// from side A into side B and is flipped when the pair is canonicalized. Both
// values are body user data, not handles, so they stay valid while a body is
// pending creation.
//
// `impulse` is the summed normal impulse in N*s estimated from the pre-solve
// velocities (Jolt does not expose solver impulses from the contact listener).
// It is conservative for two-body collisions and can overestimate when more
// than two bodies meet at the same point. `contact_points` is the number of
// manifold points that contributed. Removed events carry zeroes because the
// manifold is already gone.
struct ContactEvent {
    u64 user_a = 0;
    u64 user_b = 0;
    ContactPhase phase = ContactPhase::Added;
    Vec3 point{};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    f32 impulse = 0.0f;
    u32 contact_points = 0;
};

enum class ActivationPhase : u8 { Activated = 0, Deactivated = 1 };

struct ActivationEvent {
    u64 user_data = 0;
    ActivationPhase phase = ActivationPhase::Activated;
};

} // namespace whale::physics
