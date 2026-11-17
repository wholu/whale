#pragma once

#include "whale/core/Config.h"
#include "whale/math/Vec.h"

namespace whale::particles {

// PCG32 (XSH-RR). Small, fast, and fully deterministic for a given seed and
// stream on every platform: it uses only integer arithmetic. Particle spawns
// derive one generator per particle from (seed, serial), so the sample for a
// particle does not depend on how many draws earlier particles consumed.
class Pcg32 {
public:
    Pcg32() = default;
    explicit Pcg32(u64 seed, u64 stream = 1);

    void seed(u64 seed, u64 stream = 1);
    [[nodiscard]] u32 next_u32();
    [[nodiscard]] u64 next_u64();

    // [0, 1)
    [[nodiscard]] f32 next_f32();
    // [min, max); returns min when max <= min.
    [[nodiscard]] f32 range(f32 min, f32 max);
    // Inclusive integer range. Returns min when max <= min.
    [[nodiscard]] u32 range_u32(u32 min, u32 max);

    [[nodiscard]] Vec3 unit_vector();
    // Uniform by volume using rejection sampling in the unit cube. Bounded so
    // a pathological stream still terminates.
    [[nodiscard]] Vec3 point_in_unit_sphere();
    [[nodiscard]] Vec3 point_in_hemisphere(const Vec3& axis);
    [[nodiscard]] Vec3 point_in_box(const Vec3& extents);
    // Uniform point on a disc of the given radius in the plane perpendicular
    // to `normal`.
    [[nodiscard]] Vec3 point_in_disc(const Vec3& normal, f32 radius);
    // Direction inside a cone around `axis` with the given half angle.
    [[nodiscard]] Vec3 cone_direction(const Vec3& axis, f32 half_angle_radians);

    [[nodiscard]] u64 state() const noexcept { return state_; }
    void set_state(u64 state) noexcept { state_ = state; }

private:
    u64 state_ = 0x853c49e6748fea9bULL;
    u64 increment_ = 0xda3e39cb94b95bdbULL;
};

// Builds a two-component seed from an authoring seed and an emitter instance
// id. Keeping the mix in one place makes replays reproducible.
[[nodiscard]] constexpr u64 mix_particle_seed(u64 seed, u64 emitter_id) noexcept {
    u64 value = seed + 0x9E3779B97F4A7C15ULL * (emitter_id + 1ULL);
    value ^= value >> 30;
    value *= 0xBF58476D1CE4E5B9ULL;
    value ^= value >> 27;
    value *= 0x94D049BB133111EBULL;
    value ^= value >> 31;
    return value;
}

} // namespace whale::particles
