#pragma once

#include "whale/math/Vec.h"

#include <array>

namespace whale::anim {

// One ground contact for a foot. `point` is model space and `normal` points
// away from the ground. A miss keeps the animated foot: this module never
// invents ground.
struct FootGroundSample {
    bool hit = false;
    Vec3 point{};
    Vec3 normal{0.0f, 1.0f, 0.0f};
};

// A ground trace supplied by the caller. The animation module stays free of
// physics: the scene (or a test) plugs a query in and the module turns a foot
// into a ground sample.
//
// The trace runs in model space, starts at `origin`, follows `direction` and
// stops at `max_distance`. It returns true and fills `out_sample` with the
// blocking hit. `collision_mask` is passed through unchanged so the trace
// implementation can apply its own layer filtering.
struct FootGroundQuery {
    using TraceFn = bool (*)(const void* user, const Vec3& origin, const Vec3& direction, f32 max_distance,
                             u32 collision_mask, FootGroundSample& out_sample);

    const void* user = nullptr;
    TraceFn trace = nullptr;

    // Layer bits the trace accepts. Zero disables the query.
    u32 collision_mask = 0xFFFFFFFFu;
    // Trace length below the foot, in model units.
    f32 trace_distance = 0.60f;
    // A hit steeper than this (measured against the model up axis) is treated
    // as a miss: a wall is not ground.
    f32 max_slope_degrees = 55.0f;

    [[nodiscard]] bool valid() const noexcept {
        return trace != nullptr && collision_mask != 0u && trace_distance > 0.0f;
    }
};

// Analytic ground primitives used by the built-in field. A primitive is only
// considered when its mask and the query mask overlap.
struct FootGroundPrimitive {
    enum class Kind : u8 {
        Sphere = 0,
        Box,
        Plane,
        Cylinder,
    };

    Kind kind = Kind::Sphere;
    Vec3 center{};
    Vec3 half_extents{0.5f, 0.5f, 0.5f};
    f32 radius = 0.5f;
    Vec3 normal{0.0f, 1.0f, 0.0f};
    u32 collision_mask = 0xFFFFFFFFu;
};

// A fixed-capacity analytic ground. The field owns no allocation: the
// primitives live in a fixed array and the trace is a closed-form ray test.
//
// Determinism: the closest hit wins and a tie keeps the lower primitive index,
// so the same field always produces the same sample.
class FootGroundField {
public:
    static constexpr u32 kMaxPrimitives = 64;

    void clear() noexcept { count_ = 0; }
    [[nodiscard]] u32 primitive_count() const noexcept { return count_; }
    [[nodiscard]] const FootGroundPrimitive& primitive(u32 index) const noexcept {
        return primitives_[index];
    }

    // Returns false when the field is full or the primitive is degenerate.
    bool add_sphere(const Vec3& center, f32 radius, u32 collision_mask) noexcept;
    bool add_box(const Vec3& center, const Vec3& half_extents, u32 collision_mask) noexcept;
    bool add_plane(const Vec3& point_on_plane, const Vec3& normal, u32 collision_mask) noexcept;
    // Vertical (world Y) finite cylinder: center, radius and half-height.
    bool add_cylinder(const Vec3& center, f32 radius, f32 half_height, u32 collision_mask) noexcept;

    // Closest blocking hit along the ray. `direction` must be normalized.
    [[nodiscard]] bool trace(const Vec3& origin, const Vec3& direction, f32 max_distance, u32 collision_mask,
                             FootGroundSample& out_sample) const noexcept;

    // Adapter for FootGroundQuery::TraceFn.
    static bool trace_field(const void* user, const Vec3& origin, const Vec3& direction, f32 max_distance,
                            u32 collision_mask, FootGroundSample& out_sample) noexcept;

private:
    std::array<FootGroundPrimitive, kMaxPrimitives> primitives_{};
    u32 count_ = 0;
};

} // namespace whale::anim
