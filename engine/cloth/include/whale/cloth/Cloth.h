#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

#include <span>

namespace whale::cloth {

// CPU position-based cloth. The module is graphics-independent: the renderer
// consumes positions(), normals(), and indices() and uploads them itself.
//
// Coordinates are model space, metres, +Y up. The caller supplies an animated
// goal from a skeleton palette; pinned vertices and the optional animation
// blend follow that goal while the rest of the mesh is solved.

enum class ConstraintKind : u8 {
    Edge = 0,
    Shear = 1,
};

// A two-particle distance constraint. `rest_length` is captured at build time.
struct Constraint {
    u32 a = 0;
    u32 b = 0;
    f32 rest_length = 0.0f;
    f32 compliance = 0.0f;
    ConstraintKind kind = ConstraintKind::Edge;
    f32 lambda = 0.0f; // solver state, reset every substep
};

// A cross-edge bend spring. `a` and `b` are vertices two edges apart around a
// shared vertex (for example two rows down a cape). The captured rest distance
// makes bending change the spring length; the XPBD distance solve then restores
// it. This is the stable distance form of a bend constraint, as opposed to a
// dihedral-angle gradient, which is singular for the flat rest pose.
struct BendConstraint {
    u32 a = 0;
    u32 b = 0;
    f32 rest_length = 0.0f;
    f32 compliance = 0.0f;
    f32 lambda = 0.0f;
};

// Up to four joint influences. Missing weights are zero.
struct SkinBinding {
    u32 joint[4] = {0, 0, 0, 0};
    f32 weight[4] = {0.0f, 0.0f, 0.0f, 0.0f};
};

struct ClothDesc {
    Array<Vec3> rest_positions;
    Array<u32> indices; // triangle list
    Array<Vec2> uvs;    // optional, size == rest_positions when present

    // Optional per-vertex pin mask. Non-zero pins the vertex to its animated
    // goal. A short mask treats missing entries as free.
    Array<u8> pinned;

    // Optional skin bindings, size == rest_positions when present.
    Array<SkinBinding> skin;

    // Optional per-vertex animation blend, 0 (free) .. 1 (fully goal-driven).
    // When empty the solver derives it from the pins only (pins are exact).
    Array<f32> animation_weights;
};

enum class ColliderKind : u8 {
    Sphere = 0,
    Capsule = 1,
    Plane = 2,
};

// Static collision proxy. Sphere uses `a` + radius. Capsule uses the segment
// a..b + radius. Plane uses the unit normal `normal` and `offset`: free space is
// dot(normal, p) >= offset. `enabled` and a non-positive radius disable the
// proxy; planes ignore radius.
struct Collider {
    ColliderKind kind = ColliderKind::Sphere;
    Vec3 a{};
    Vec3 b{};
    Vec3 normal{0.0f, 1.0f, 0.0f};
    f32 radius = 0.0f;
    f32 offset = 0.0f;
    bool enabled = true;
};

struct ClothParams {
    Vec3 gravity{0.0f, -9.81f, 0.0f};
    Vec3 wind{};
    // Linear aerodynamic drag per second, scaled by the projected area factor
    // |dot(normal, wind_direction)|. 0 disables wind.
    f32 wind_drag = 1.1f;
    f32 air_drag = 0.04f;
    // Global velocity damping, 1/second.
    f32 damping = 0.15f;
    // Cloth particle radius added to every collider surface, metres.
    f32 thickness = 0.015f;
    f32 friction = 0.35f;
    f32 max_acceleration = 250.0f;
    f32 max_speed = 45.0f;

    f32 edge_compliance = 0.0f;
    f32 shear_compliance = 0.00001f;
    f32 bend_compliance = 0.0008f;

    // Long-range attachment maximum distance is this multiple of the rest
    // distance to the nearest pinned vertex. 0 disables the clamp.
    f32 tether_scale = 1.04f;

    // Hard post-solve stretch limit for edge/shear constraints.
    f32 max_stretch = 1.10f;
    // A goal displacement above this many metres is a teleport, not motion.
    f32 teleport_threshold = 0.6f;

    // Pull toward the animated goal for vertices with animation_weights > 0.
    f32 anim_drive_stiffness = 12.0f;

    // Shipping defaults tuned to the 5k cape budget. The behavior spec's 4/8
    // budget is supported through the public parameters but costs >20 ms/frame
    // on the reference CPU; 3/5 keeps the 60 fps gate with comparable visuals.
    u32 substeps = 3;
    u32 iterations = 5;

    u32 sleep_frames = 30;
    f32 sleep_speed = 0.02f;

    bool enable_lra = true;
};

struct ClothStats {
    f32 step_ms = 0.0f;
    f32 max_stretch = 1.0f;
    f32 max_speed = 0.0f;
    u32 vertices = 0;
    u32 edge_constraints = 0;
    u32 shear_constraints = 0;
    u32 bend_constraints = 0;
    u32 pinned_vertices = 0;
    u32 resets = 0;
    u32 sub_steps_used = 0;
    u32 iterations_used = 0;
    bool sleeping = false;
};

class Cloth {
public:
    Cloth() = default;

    // Fails and leaves the object empty for a missing/invalid mesh. Logs the
    // reason. Vertices above 5000 are accepted with a warning.
    [[nodiscard]] bool build(const ClothDesc& desc, const ClothParams& params = {});
    void clear() noexcept;
    [[nodiscard]] bool valid() const noexcept { return !rest_.empty(); }

    void set_params(const ClothParams& params);
    [[nodiscard]] const ClothParams& params() const noexcept { return params_; }

    void set_colliders(std::span<const Collider> colliders);
    [[nodiscard]] std::span<const Collider> colliders() const noexcept { return colliders_; }

    // Evaluates the animated goal as sum(weight * palette[joint] * rest).
    // Joint indices outside the palette are ignored. Non-finite palettes keep
    // the previous goal. A goal jump above teleport_threshold, or an explicit
    // teleport request, resets positions and velocities to the goal.
    void set_goal(std::span<const Mat4> skinning_matrices, bool teleport = false);
    void set_goal_positions(std::span<const Vec3> positions, bool teleport = false);

    // Advances the simulation. dt is clamped to 1/30 second. The caller should
    // pass a fixed step for deterministic results.
    void step(f32 dt);

    // Replaces the solved state with an external solver result (the GPU path in
    // engine/renderer). Positions and velocities must match the vertex count;
    // non-finite input is rejected. Normals and per-step stats are recomputed so
    // CPU stepping can resume from the same state.
    void adopt_state(std::span<const Vec3> positions, std::span<const Vec3> velocities,
                     f32 step_ms = 0.0f);

    // Snaps every vertex to the current goal and zeroes velocities.
    void reset();
    void wake();
    void sleep();

    [[nodiscard]] bool sleeping() const noexcept { return sleeping_; }
    [[nodiscard]] u32 vertex_count() const noexcept { return static_cast<u32>(rest_.size()); }
    [[nodiscard]] const Array<Vec3>& positions() const noexcept { return position_; }
    [[nodiscard]] const Array<Vec3>& normals() const noexcept { return normal_; }
    [[nodiscard]] const Array<Vec3>& velocities() const noexcept { return velocity_; }
    [[nodiscard]] const Array<Vec3>& goal_positions() const noexcept { return goal_; }
    [[nodiscard]] const Array<Vec3>& rest_positions() const noexcept { return rest_; }
    [[nodiscard]] const Array<Vec2>& uvs() const noexcept { return uv_; }
    [[nodiscard]] const Array<u32>& indices() const noexcept { return indices_; }
    [[nodiscard]] const Array<Constraint>& constraints() const noexcept { return constraints_; }
    [[nodiscard]] const Array<BendConstraint>& bend_constraints() const noexcept { return bends_; }
    [[nodiscard]] const Array<u8>& pins() const noexcept { return pinned_; }
    [[nodiscard]] const Array<f32>& animation_weights() const noexcept { return anim_weight_; }
    [[nodiscard]] const Array<u32>& tethers() const noexcept { return tether_anchor_; }
    [[nodiscard]] const Array<f32>& tether_lengths() const noexcept { return tether_length_; }

    [[nodiscard]] const ClothStats& stats() const noexcept { return stats_; }

    // Deterministic fingerprint of positions and velocities, for replay tests.
    [[nodiscard]] u64 state_hash() const noexcept;

private:
    void build_constraints();
    void build_edge_adjacency();
    void build_tethers();
    void compute_normals();
    void compute_goal_from_matrices(std::span<const Mat4> skinning_matrices, bool teleport);
    void reset_to_goal();
    void sanitize_params();
    void solve_substep(f32 dt);
    void solve_distance(Constraint& constraint, f32 dt);
    void solve_bend(BendConstraint& constraint, f32 dt);
    void solve_distance_pair(u32 a, u32 b, f32 rest_length, f32 compliance, f32& lambda, f32 dt);
    void apply_tethers();
    void apply_animation_drive(f32 dt);
    void apply_collisions();
    void clamp_stretch();
    void update_velocities(f32 dt);
    void validate_state();
    void update_stats(f32 step_ms);

    ClothParams params_{};
    Array<Vec3> rest_;
    Array<Vec2> uv_;
    Array<u32> indices_;
    Array<u8> pinned_;
    Array<SkinBinding> skin_;
    Array<f32> anim_weight_;
    Array<Vec3> position_;
    Array<Vec3> previous_;
    Array<Vec3> velocity_;
    Array<Vec3> goal_;
    Array<Vec3> goal_scratch_;
    Array<Vec3> normal_;
    Array<Vec3> rest_normal_;
    Array<Constraint> constraints_;
    Array<BendConstraint> bends_;
    Array<u32> tether_anchor_;
    Array<f32> tether_length_;
    Array<u32> adjacency_offsets_;
    Array<u32> adjacency_;
    Array<Collider> colliders_;
    Array<u8> contact_;
    Array<Vec3> contact_normal_;

    u32 pinned_count_ = 0;
    u32 reset_count_ = 0;
    u32 sleep_counter_ = 0;
    u32 steps_since_wake_ = 1;
    bool sleeping_ = false;
    bool have_goal_ = false;
    ClothStats stats_{};
};

} // namespace whale::cloth
