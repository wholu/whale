#pragma once

#include "whale/core/Config.h"
#include "whale/math/AABB.h"
#include "whale/math/Mat4.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"

namespace whale::game {

// Fixed-step render interpolation.
//
// Gameplay advances in whole fixed steps; a display frame almost never lands on
// a step boundary. These helpers sample the span between the previous and the
// current step for rendering only. Nothing here writes back into the
// simulation: GameWorld snapshots its state after each tick and the renderer
// reads the sampled values.

// Fraction of the way from the previous step to the current one.
// `accumulator` is the leftover fixed-step time from GameApp's accumulator.
// Non-finite or degenerate input falls back to the latest state (alpha 1).
[[nodiscard]] f32 interpolation_alpha(f32 accumulator, f32 fixed_step) noexcept;

// Shortest-arc angle blend. The result is wrapped to (-pi, pi] so a yaw that
// crosses the seam does not spin the long way around.
[[nodiscard]] f32 interpolate_angle(f32 previous, f32 current, f32 alpha) noexcept;

// Blends two TRS matrices: translation and scale linearly, rotation with a
// shortest-arc slerp recovered from the orthonormalized basis. `alpha` is
// clamped to [0, 1]; non-finite input returns `current`.
[[nodiscard]] Mat4 interpolate_transform(const Mat4& previous, const Mat4& current, f32 alpha) noexcept;

// Rotation part of a TRS matrix. Scales the columns to unit length first so a
// non-uniformly scaled transform still yields a valid quaternion.
[[nodiscard]] Quat rotation_from_transform(const Mat4& transform) noexcept;

// Same decomposition, but with an explicit fallback for a collapsed basis.
// Used by the per-instance render path so one object's last valid basis can
// never leak into another's; gate OFF ignores `fallback` and is identical to
// the single-argument form.
[[nodiscard]] Quat rotation_from_transform(const Mat4& transform, const Quat& fallback) noexcept;

// Previous/current pair for objects whose rendered transform is arbitrary TRS
// (dynamic props, vehicle parts).
struct TransformHistory {
    Mat4 previous = Mat4::identity();
    Mat4 current = Mat4::identity();
    bool has_previous = false;

    // First sample: both ends start at `transform`, so the first frame renders
    // without a streak from the identity.
    void snap(const Mat4& transform) noexcept;
    // Shift current into previous and store the new step's transform.
    void advance(const Mat4& transform) noexcept;
    [[nodiscard]] Mat4 matrix(f32 alpha) const noexcept;
};

// Previous/current pair for upright characters and the vehicle chase target.
// Position and yaw are stored separately because the camera pivot needs the
// feet position, not the composed matrix.
struct YawHistory {
    Vec3 previous_position{};
    Vec3 position{};
    f32 previous_yaw = 0.0f;
    f32 yaw = 0.0f;
    bool has_previous = false;

    void snap(const Vec3& feet_position, f32 yaw_radians) noexcept;
    void advance(const Vec3& feet_position, f32 yaw_radians) noexcept;
    [[nodiscard]] Vec3 position_at(f32 alpha) const noexcept;
    [[nodiscard]] f32 yaw_at(f32 alpha) const noexcept;
    [[nodiscard]] Mat4 matrix_at(f32 alpha) const noexcept;
};

// Component-wise AABB blend; used for camera obstruction tests against moving
// props so the camera follows the interpolated visual.
[[nodiscard]] AABB interpolate_bounds(const AABB& previous, const AABB& current, f32 alpha) noexcept;

// ---- opt-in render scale-error smoothing (process-wide, default OFF) --------
//

// post-resim error interpolation

// Cadence captures, replay tape or folded simulation steps, so this is the
// RENDER-SIDE analogue only: an additive scale correction that fades over the
// remaining render alpha, with snap/clear decisions and follower-chain
// composition. It is NOT a literal StateCache rewind, and it changes no
// wire/JSON/save format (no new member reaches a save document). The shipped
// entry points are
// GameApp::run -> GameWorld::set_render_alpha / instance_transform ->
// GameRendererGraph::item_model -> game::interpolate_transform; the gate is
// installed at the two Whale-owned seams (GameWorld and this module) because
// the app and renderer graph files are read-only for this port.
//
// Gate OFF keeps every matrix byte-identical to v1 and never touches the state
// below. Gate ON:
//   * `matrix_scale` returns SIGNED axis lengths (determinant convention: a
//     mirrored basis negates X) so a mirror survives decomposition/composition
//     instead of being silently turned into a positive scale;
//   * `rotation_from_transform` keeps the last valid rotation basis when a
//     column collapses (for example a scale corrected to zero);
//   * a correction is an ADDITIVE difference from the simulated scale:
//     rendered = simulated + error * (1 - alpha), so a landing at zero still
//     fades out instead of popping;
//   * `kMinErrorScale` (largest absolute axis error) gates both the
//     negligible-skip and keep-existing-fade decisions; a jump over
//     `kScaleErrorSnapThreshold` publishes the target immediately;
//   * follower links compose one at a time up to `kMaxScaleErrorChainDepth` -
//     there is no rigid-motion shortcut that could drop a parent's scale.
void set_render_scale_error_smoothing_enabled(bool enabled) noexcept;
[[nodiscard]] bool render_scale_error_smoothing_enabled() noexcept;

inline constexpr f32 kMinErrorScale = 1.0e-3f;
inline constexpr f32 kScaleErrorSnapThreshold = 4.0f;
inline constexpr u32 kMaxScaleErrorChainDepth = 64;

// Resettable process-wide counters (`reset_scale_error_stats` also drops the
// cached rotation basis used by the single-argument helper).
struct ScaleErrorStats {
    u64 errors_started = 0;
    u64 fades_kept = 0;
    u64 negligible_skips = 0;
    u64 snaps = 0;
};

[[nodiscard]] ScaleErrorStats scale_error_stats() noexcept;
void reset_scale_error_stats() noexcept;

// Pure helpers, usable by tests with no GPU and no GameWorld. `matrix_scale`
// is sign-preserving only while the gate is ON; `compose_trs` is unchanged.
[[nodiscard]] Vec3 matrix_scale(const Mat4& transform) noexcept;
[[nodiscard]] Mat4 compose_trs(const Vec3& position, const Quat& rotation, const Vec3& scale) noexcept;

// Per-instance error state, also usable as one link of a follower chain.
// `world` is the matrix this link rendered on the last interpolation call;
// `parent` points at the link above it (nullptr for a root). Pointers are
// owned by the caller (GameWorld keeps them in one stable allocation).
struct ScaleErrorState {
    Vec3 simulated_scale{};
    Vec3 error{};
    bool initialized = false;
    bool live = false;
    Quat last_rotation = Quat::identity();
    Mat4 world = Mat4::identity();
    const ScaleErrorState* parent = nullptr;
};

// Overload used by the shipped render path. Gate OFF is a pass-through to the
// v1 three-argument form and leaves `state` untouched.
[[nodiscard]] Mat4 interpolate_transform(const Mat4& previous, const Mat4& current, f32 alpha,
                                         ScaleErrorState& state) noexcept;

// `previous`, `current` and `target` are the three live source pointers of the
// correction. When ALL are null the object has landed: the stored error and
// its follower composition are cleared. Any non-null pointer means the source
// is still live and the state is left alone.
void scale_error_land(const Mat4* previous, const Mat4* current, const Mat4* target,
                      ScaleErrorState& state) noexcept;

// Composes `local` through every parent link, one link at a time, including
// each link's scale. A corrupt/cyclic chain cannot spin: traversal stops at
// `kMaxScaleErrorChainDepth`. `out_depth` (when non-null) receives the number
// of links actually composed. Gate OFF returns `local` unchanged.
[[nodiscard]] Mat4 compose_scale_error_chain(const Mat4& local, const ScaleErrorState* parent,
                                             u32* out_depth = nullptr) noexcept;

} // namespace whale::game
