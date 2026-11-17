#include "whale/particles/ParticleRng.h"

#include "whale/math/Math.h"

#include <cmath>

namespace whale::particles {
namespace {

constexpr u64 kMultiplier = 6364136223846793005ULL;

[[nodiscard]] u32 rotate_right(u32 value, u32 amount) {
    return (value >> amount) | (value << ((32u - amount) & 31u));
}

[[nodiscard]] Vec3 make_basis(const Vec3& axis, Vec3& tangent, Vec3& bitangent) {
    const Vec3 normalized = length_squared(axis) > kEpsilon ? normalize(axis) : Vec3::unit_y();
    const Vec3 reference = std::fabs(normalized.y) < 0.9f ? Vec3::unit_y() : Vec3::unit_x();
    tangent = normalize(cross(reference, normalized));
    if (length_squared(tangent) <= kEpsilon) {
        tangent = Vec3::unit_x();
    }
    bitangent = cross(normalized, tangent);
    return normalized;
}

} // namespace

Pcg32::Pcg32(u64 seed_value, u64 stream) {
    seed(seed_value, stream);
}

void Pcg32::seed(u64 seed_value, u64 stream) {
    state_ = 0u;
    increment_ = (stream << 1u) | 1u;
    (void)next_u32();
    state_ += seed_value;
    (void)next_u32();
}

u32 Pcg32::next_u32() {
    const u64 old_state = state_;
    state_ = old_state * kMultiplier + increment_;
    const u32 xorshifted = static_cast<u32>(((old_state >> 18u) ^ old_state) >> 27u);
    const u32 rotation = static_cast<u32>(old_state >> 59u);
    return rotate_right(xorshifted, rotation);
}

u64 Pcg32::next_u64() {
    const u64 high = next_u32();
    const u64 low = next_u32();
    return (high << 32u) | low;
}

f32 Pcg32::next_f32() {
    // 24 bits of mantissa: exact in f32 and strictly less than 1.
    return static_cast<f32>(next_u32() >> 8u) * (1.0f / 16777216.0f);
}

f32 Pcg32::range(f32 min_value, f32 max_value) {
    if (max_value <= min_value) {
        return min_value;
    }
    return min_value + (max_value - min_value) * next_f32();
}

u32 Pcg32::range_u32(u32 min_value, u32 max_value) {
    if (max_value <= min_value) {
        return min_value;
    }
    const u64 span = static_cast<u64>(max_value) - static_cast<u64>(min_value) + 1ULL;
    // 64-bit multiply-high maps the stream into [0, span) without modulo bias
    // for the ranges used by particle counts.
    const u64 product = static_cast<u64>(next_u32()) * span;
    return min_value + static_cast<u32>(product >> 32u);
}

Vec3 Pcg32::unit_vector() {
    const f32 z = 2.0f * next_f32() - 1.0f;
    const f32 azimuth = kTwoPi * next_f32();
    const f32 radius = std::sqrt(max_value(0.0f, 1.0f - z * z));
    return {radius * std::cos(azimuth), radius * std::sin(azimuth), z};
}

Vec3 Pcg32::point_in_unit_sphere() {
    for (u32 attempt = 0; attempt < 64u; ++attempt) {
        const Vec3 candidate{2.0f * next_f32() - 1.0f, 2.0f * next_f32() - 1.0f,
                             2.0f * next_f32() - 1.0f};
        if (length_squared(candidate) <= 1.0f) {
            return candidate;
        }
    }
    return Vec3::zero();
}

Vec3 Pcg32::point_in_hemisphere(const Vec3& axis) {
    const Vec3 normalized = length_squared(axis) > kEpsilon ? normalize(axis) : Vec3::unit_y();
    Vec3 point = point_in_unit_sphere();
    if (dot(point, normalized) < 0.0f) {
        point = -point;
    }
    return point;
}

Vec3 Pcg32::point_in_box(const Vec3& extents) {
    return {range(-extents.x, extents.x), range(-extents.y, extents.y), range(-extents.z, extents.z)};
}

Vec3 Pcg32::point_in_disc(const Vec3& normal, f32 radius) {
    Vec3 tangent;
    Vec3 bitangent;
    const Vec3 axis = make_basis(normal, tangent, bitangent);
    (void)axis;
    const f32 distance = radius * std::sqrt(next_f32());
    const f32 angle = kTwoPi * next_f32();
    return tangent * (distance * std::cos(angle)) + bitangent * (distance * std::sin(angle));
}

Vec3 Pcg32::cone_direction(const Vec3& axis, f32 half_angle_radians) {
    Vec3 tangent;
    Vec3 bitangent;
    const Vec3 normalized = make_basis(axis, tangent, bitangent);
    const f32 half_angle = clamp(half_angle_radians, 0.0f, kPi);
    const f32 cos_half = std::cos(half_angle);
    const f32 cos_theta = 1.0f - next_f32() * (1.0f - cos_half);
    const f32 sin_theta = std::sqrt(max_value(0.0f, 1.0f - cos_theta * cos_theta));
    const f32 azimuth = kTwoPi * next_f32();
    return normalized * cos_theta + tangent * (sin_theta * std::cos(azimuth)) +
           bitangent * (sin_theta * std::sin(azimuth));
}

} // namespace whale::particles
