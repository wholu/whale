#pragma once

#include <cmath>

#include "whale/core/Config.h"

namespace whale {

struct Vec2 {
    f32 x = 0.0f;
    f32 y = 0.0f;

    constexpr Vec2() = default;
    constexpr Vec2(f32 x_value, f32 y_value) : x(x_value), y(y_value) {}

    [[nodiscard]] constexpr Vec2 operator+(const Vec2& other) const { return {x + other.x, y + other.y}; }
    [[nodiscard]] constexpr Vec2 operator-(const Vec2& other) const { return {x - other.x, y - other.y}; }
    [[nodiscard]] constexpr Vec2 operator*(f32 scalar) const { return {x * scalar, y * scalar}; }
    [[nodiscard]] constexpr Vec2 operator/(f32 scalar) const { return {x / scalar, y / scalar}; }
    constexpr Vec2& operator+=(const Vec2& other) { x += other.x; y += other.y; return *this; }
    constexpr Vec2& operator-=(const Vec2& other) { x -= other.x; y -= other.y; return *this; }
    constexpr Vec2& operator*=(f32 scalar) { x *= scalar; y *= scalar; return *this; }
};

struct Vec3 {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;

    constexpr Vec3() = default;
    constexpr Vec3(f32 x_value, f32 y_value, f32 z_value) : x(x_value), y(y_value), z(z_value) {}
    constexpr explicit Vec3(f32 value) : x(value), y(value), z(value) {}

    [[nodiscard]] static constexpr Vec3 zero() { return {0.0f, 0.0f, 0.0f}; }
    [[nodiscard]] static constexpr Vec3 one() { return {1.0f, 1.0f, 1.0f}; }
    [[nodiscard]] static constexpr Vec3 unit_x() { return {1.0f, 0.0f, 0.0f}; }
    [[nodiscard]] static constexpr Vec3 unit_y() { return {0.0f, 1.0f, 0.0f}; }
    [[nodiscard]] static constexpr Vec3 unit_z() { return {0.0f, 0.0f, 1.0f}; }

    [[nodiscard]] constexpr Vec3 operator+(const Vec3& other) const {
        return {x + other.x, y + other.y, z + other.z};
    }
    [[nodiscard]] constexpr Vec3 operator-(const Vec3& other) const {
        return {x - other.x, y - other.y, z - other.z};
    }
    [[nodiscard]] constexpr Vec3 operator-() const { return {-x, -y, -z}; }
    [[nodiscard]] constexpr Vec3 operator*(f32 scalar) const { return {x * scalar, y * scalar, z * scalar}; }
    [[nodiscard]] constexpr Vec3 operator/(f32 scalar) const { return {x / scalar, y / scalar, z / scalar}; }
    [[nodiscard]] constexpr Vec3 operator*(const Vec3& other) const {
        return {x * other.x, y * other.y, z * other.z};
    }

    constexpr Vec3& operator+=(const Vec3& other) { x += other.x; y += other.y; z += other.z; return *this; }
    constexpr Vec3& operator-=(const Vec3& other) { x -= other.x; y -= other.y; z -= other.z; return *this; }
    constexpr Vec3& operator*=(f32 scalar) { x *= scalar; y *= scalar; z *= scalar; return *this; }
    constexpr Vec3& operator/=(f32 scalar) { x /= scalar; y /= scalar; z /= scalar; return *this; }
};

struct Vec4 {
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 z = 0.0f;
    f32 w = 0.0f;

    constexpr Vec4() = default;
    constexpr Vec4(f32 x_value, f32 y_value, f32 z_value, f32 w_value)
        : x(x_value), y(y_value), z(z_value), w(w_value) {}
    constexpr Vec4(const Vec3& value, f32 w_value) : x(value.x), y(value.y), z(value.z), w(w_value) {}

    [[nodiscard]] static constexpr Vec4 zero() { return {0.0f, 0.0f, 0.0f, 0.0f}; }

    [[nodiscard]] constexpr Vec3 xyz() const { return {x, y, z}; }

    [[nodiscard]] constexpr Vec4 operator+(const Vec4& other) const {
        return {x + other.x, y + other.y, z + other.z, w + other.w};
    }
    [[nodiscard]] constexpr Vec4 operator-(const Vec4& other) const {
        return {x - other.x, y - other.y, z - other.z, w - other.w};
    }
    [[nodiscard]] constexpr Vec4 operator*(f32 scalar) const {
        return {x * scalar, y * scalar, z * scalar, w * scalar};
    }
};

[[nodiscard]] constexpr f32 dot(const Vec2& a, const Vec2& b) { return a.x * b.x + a.y * b.y; }
[[nodiscard]] constexpr f32 dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
[[nodiscard]] constexpr f32 dot(const Vec4& a, const Vec4& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
}

[[nodiscard]] constexpr Vec3 cross(const Vec3& a, const Vec3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

[[nodiscard]] constexpr f32 length_squared(const Vec2& value) { return dot(value, value); }
[[nodiscard]] constexpr f32 length_squared(const Vec3& value) { return dot(value, value); }
[[nodiscard]] inline f32 length(const Vec2& value) { return std::sqrt(length_squared(value)); }
[[nodiscard]] inline f32 length(const Vec3& value) { return std::sqrt(length_squared(value)); }

[[nodiscard]] inline Vec2 normalize(const Vec2& value) {
    const f32 squared = length_squared(value);
    if (squared <= 0.0f) {
        return Vec2{};
    }
    return value / std::sqrt(squared);
}

[[nodiscard]] inline Vec3 normalize(const Vec3& value) {
    const f32 squared = length_squared(value);
    if (squared <= 0.0f) {
        return Vec3{};
    }
    return value / std::sqrt(squared);
}

[[nodiscard]] inline f32 distance(const Vec3& a, const Vec3& b) { return length(a - b); }

} // namespace whale
