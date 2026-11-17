#pragma once

#include <cmath>

#include "whale/math/Math.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

namespace whale {

// Unit quaternion (x, y, z, w). Rotates vectors with v' = q * v * q^-1.
struct Quat {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;
    f32 w = 1.0f;

    constexpr Quat() = default;
    constexpr Quat(f32 x_value, f32 y_value, f32 z_value, f32 w_value)
        : x(x_value), y(y_value), z(z_value), w(w_value) {}

    [[nodiscard]] static constexpr Quat identity() { return {0.0f, 0.0f, 0.0f, 1.0f}; }

    [[nodiscard]] static Quat from_axis_angle(const Vec3& axis, f32 angle_radians) {
        const Vec3 normalized_axis = ::whale::normalize(axis);
        const f32 half_angle = angle_radians * 0.5f;
        const f32 sine = std::sin(half_angle);
        return {normalized_axis.x * sine,
                normalized_axis.y * sine,
                normalized_axis.z * sine,
                std::cos(half_angle)};
    }

    // YXZ order: yaw around Y, then pitch around X, then roll around Z.
    [[nodiscard]] static Quat from_euler(f32 pitch, f32 yaw, f32 roll) {
        const Quat qx = from_axis_angle(Vec3::unit_x(), pitch);
        const Quat qy = from_axis_angle(Vec3::unit_y(), yaw);
        const Quat qz = from_axis_angle(Vec3::unit_z(), roll);
        return qy * qx * qz;
    }

    [[nodiscard]] f32 length_squared() const { return x * x + y * y + z * z + w * w; }
    [[nodiscard]] f32 length() const { return std::sqrt(length_squared()); }

    // Four-dimensional dot product. Two unit quaternions are the same rotation
    // when the absolute value is 1, which is how tests compare orientation
    // results without pinning a sign (q and -q are the same rotation).
    [[nodiscard]] constexpr f32 dot(const Quat& other) const {
        return x * other.x + y * other.y + z * other.z + w * other.w;
    }

    [[nodiscard]] Quat normalized() const {
        const f32 squared = length_squared();
        if (squared <= 0.0f) {
            return identity();
        }
        const f32 inverse_length = 1.0f / std::sqrt(squared);
        return {x * inverse_length, y * inverse_length, z * inverse_length, w * inverse_length};
    }

    void normalize() { *this = normalized(); }

    [[nodiscard]] constexpr Quat conjugate() const { return {-x, -y, -z, w}; }

    [[nodiscard]] constexpr Quat operator*(const Quat& other) const {
        return {
            w * other.x + x * other.w + y * other.z - z * other.y,
            w * other.y - x * other.z + y * other.w + z * other.x,
            w * other.z + x * other.y - y * other.x + z * other.w,
            w * other.w - x * other.x - y * other.y - z * other.z,
        };
    }

    [[nodiscard]] Vec3 rotate(const Vec3& value) const {
        const Vec3 q_vector{x, y, z};
        const Vec3 t = cross(q_vector, value) * 2.0f;
        return value + t * w + cross(q_vector, t);
    }

    [[nodiscard]] Mat4 to_mat4() const {
        const f32 xx = x * x;
        const f32 yy = y * y;
        const f32 zz = z * z;
        const f32 xy = x * y;
        const f32 xz = x * z;
        const f32 yz = y * z;
        const f32 wx = w * x;
        const f32 wy = w * y;
        const f32 wz = w * z;

        Mat4 result = Mat4::identity();
        result.m[0] = 1.0f - 2.0f * (yy + zz);
        result.m[1] = 2.0f * (xy + wz);
        result.m[2] = 2.0f * (xz - wy);

        result.m[4] = 2.0f * (xy - wz);
        result.m[5] = 1.0f - 2.0f * (xx + zz);
        result.m[6] = 2.0f * (yz + wx);

        result.m[8] = 2.0f * (xz + wy);
        result.m[9] = 2.0f * (yz - wx);
        result.m[10] = 1.0f - 2.0f * (xx + yy);

        return result;
    }

    [[nodiscard]] static Quat slerp(const Quat& a, const Quat& b, f32 t) {
        Quat target = b;
        f32 cosine = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
        if (cosine < 0.0f) {
            target = {-b.x, -b.y, -b.z, -b.w};
            cosine = -cosine;
        }

        if (cosine > 0.9995f) {
            return Quat{a.x + (target.x - a.x) * t,
                        a.y + (target.y - a.y) * t,
                        a.z + (target.z - a.z) * t,
                        a.w + (target.w - a.w) * t}
                .normalized();
        }

        const f32 theta = std::acos(clamp(cosine, -1.0f, 1.0f));
        const f32 sine = std::sin(theta);
        const f32 weight_a = std::sin((1.0f - t) * theta) / sine;
        const f32 weight_b = std::sin(t * theta) / sine;
        return Quat{a.x * weight_a + target.x * weight_b,
                    a.y * weight_a + target.y * weight_b,
                    a.z * weight_a + target.z * weight_b,
                    a.w * weight_a + target.w * weight_b};
    }
};

} // namespace whale
