#pragma once

#include <algorithm>
#include <cmath>

#include "whale/math/Math.h"
#include "whale/math/Vec.h"

namespace whale {

// The smallest pivot the 4x4 Gauss-Jordan elimination accepts. A pivot below this
// is the singular case; see Mat4::inverse for the reported-outcome overload.
inline constexpr f32 kInversePivotFloor = 1.0e-8f;

// 4x4 matrix, column-major storage: m[col * 4 + row].
//
// The engine uses column vectors (v' = M * v), right-handed coordinates, Y up,
// and a [0, 1] clip-space depth range.
struct Mat4 {
    f32 m[16]{};

    [[nodiscard]] static constexpr Mat4 identity() {
        Mat4 result;
        result.m[0] = 1.0f;
        result.m[5] = 1.0f;
        result.m[10] = 1.0f;
        result.m[15] = 1.0f;
        return result;
    }

    [[nodiscard]] static constexpr Mat4 zero() { return Mat4{}; }

    [[nodiscard]] static constexpr Mat4 translation(const Vec3& value) {
        Mat4 result = identity();
        result.m[12] = value.x;
        result.m[13] = value.y;
        result.m[14] = value.z;
        return result;
    }

    [[nodiscard]] static constexpr Mat4 scale(const Vec3& value) {
        Mat4 result = identity();
        result.m[0] = value.x;
        result.m[5] = value.y;
        result.m[10] = value.z;
        return result;
    }

    [[nodiscard]] static Mat4 rotation_x(f32 angle_radians) {
        const f32 c = std::cos(angle_radians);
        const f32 s = std::sin(angle_radians);
        Mat4 result = identity();
        result.m[5] = c;
        result.m[6] = s;
        result.m[9] = -s;
        result.m[10] = c;
        return result;
    }

    [[nodiscard]] static Mat4 rotation_y(f32 angle_radians) {
        const f32 c = std::cos(angle_radians);
        const f32 s = std::sin(angle_radians);
        Mat4 result = identity();
        result.m[0] = c;
        result.m[2] = -s;
        result.m[8] = s;
        result.m[10] = c;
        return result;
    }

    [[nodiscard]] static Mat4 rotation_z(f32 angle_radians) {
        const f32 c = std::cos(angle_radians);
        const f32 s = std::sin(angle_radians);
        Mat4 result = identity();
        result.m[0] = c;
        result.m[1] = s;
        result.m[4] = -s;
        result.m[5] = c;
        return result;
    }

 // Right-handed perspective, depth [0, 1]. The camera looks down -Z in view space.
    [[nodiscard]] static Mat4 perspective_rh_zo(f32 field_of_view_y_radians,
                                                f32 aspect_ratio,
                                                f32 near_plane,
                                                f32 far_plane) {
        WHALE_ASSERT(aspect_ratio > 0.0f, "Aspect ratio must be positive");
        WHALE_ASSERT(near_plane > 0.0f && far_plane > near_plane, "Invalid near/far planes");

        const f32 f = 1.0f / std::tan(field_of_view_y_radians * 0.5f);
        Mat4 result;
        result.m[0] = f / aspect_ratio;
        result.m[5] = f;
        result.m[10] = far_plane / (near_plane - far_plane);
        result.m[11] = -1.0f;
        result.m[14] = (far_plane * near_plane) / (near_plane - far_plane);
        result.m[15] = 0.0f;
        return result;
    }

 // Right-handed orthographic projection, depth [0, 1].
    [[nodiscard]] static Mat4 ortho_rh_zo(f32 left, f32 right, f32 bottom, f32 top, f32 near_plane,
                                          f32 far_plane) {
        WHALE_ASSERT(right != left && top != bottom && far_plane != near_plane, "Degenerate ortho matrix");

        Mat4 result = identity();
        result.m[0] = 2.0f / (right - left);
        result.m[5] = 2.0f / (top - bottom);
        result.m[10] = -1.0f / (far_plane - near_plane);
        result.m[12] = -(right + left) / (right - left);
        result.m[13] = -(top + bottom) / (top - bottom);
        result.m[14] = -near_plane / (far_plane - near_plane);
        result.m[15] = 1.0f;
        return result;
    }

 // Right-handed look-at view matrix.
    [[nodiscard]] static Mat4 look_at_rh(const Vec3& eye, const Vec3& center, const Vec3& up) {
        const Vec3 forward = normalize(center - eye);
        const Vec3 right = normalize(cross(forward, up));
        const Vec3 true_up = cross(right, forward);

        Mat4 result = identity();
        result.m[0] = right.x;
        result.m[4] = right.y;
        result.m[8] = right.z;
        result.m[12] = -dot(right, eye);

        result.m[1] = true_up.x;
        result.m[5] = true_up.y;
        result.m[9] = true_up.z;
        result.m[13] = -dot(true_up, eye);

        result.m[2] = -forward.x;
        result.m[6] = -forward.y;
        result.m[10] = -forward.z;
        result.m[14] = dot(forward, eye);

        return result;
    }

    [[nodiscard]] f32& operator()(usize row, usize column) { return m[column * 4 + row]; }
    [[nodiscard]] const f32& operator()(usize row, usize column) const { return m[column * 4 + row]; }

    [[nodiscard]] Mat4 operator*(const Mat4& other) const {
        Mat4 result;
        for (usize column = 0; column < 4; ++column) {
            for (usize row = 0; row < 4; ++row) {
                f32 value = 0.0f;
                for (usize k = 0; k < 4; ++k) {
                    value += m[k * 4 + row] * other.m[column * 4 + k];
                }
                result.m[column * 4 + row] = value;
            }
        }
        return result;
    }

    [[nodiscard]] Vec4 operator*(const Vec4& value) const {
        return {
            m[0] * value.x + m[4] * value.y + m[8] * value.z + m[12] * value.w,
            m[1] * value.x + m[5] * value.y + m[9] * value.z + m[13] * value.w,
            m[2] * value.x + m[6] * value.y + m[10] * value.z + m[14] * value.w,
            m[3] * value.x + m[7] * value.y + m[11] * value.z + m[15] * value.w,
        };
    }

    [[nodiscard]] Vec3 transform_point(const Vec3& point) const {
        const Vec4 result = (*this) * Vec4(point, 1.0f);
        if (std::fabs(result.w) > kEpsilon && std::fabs(result.w - 1.0f) > kEpsilon) {
            const f32 inverse_w = 1.0f / result.w;
            return {result.x * inverse_w, result.y * inverse_w, result.z * inverse_w};
        }
        return result.xyz();
    }

    [[nodiscard]] Vec3 transform_direction(const Vec3& direction) const {
        const Vec4 result = (*this) * Vec4(direction, 0.0f);
        return result.xyz();
    }

    [[nodiscard]] Mat4 transposed() const {
        Mat4 result;
        for (usize column = 0; column < 4; ++column) {
            for (usize row = 0; row < 4; ++row) {
                result.m[row * 4 + column] = m[column * 4 + row];
            }
        }
        return result;
    }

 // ---- Inversion with a reported outcome (opt-in, default off) ------------
 //

 // ("GeometryCore TMatrix3: add Inverse(bool&, RealType) to surface
 // success/failure and determinant threshold; implement original Inverse() via


 // assert, so a caller of a nearly-singular matrix received a matrix with no
 // way to tell "this is the inverse" from "this is singular"; the new overload
 // reports the outcome and lets the caller pick the determinant threshold that
 // means "too close to singular" for their data.
 //
 // Whale's host is the same 4x4 Gauss-Jordan inverse. The pivot product of
 // the elimination is the determinant for partial pivoting, so it is the
 // quantity the threshold is compared against, and it is computed in the same
 // pass as the elimination rather than by a second one.
 //
 // This port is opt-in at the call site in two ways, both recorded as Whale
 // judgements and not as the reference behaviour:
 // * the no-argument `inverse()` still returns a zero matrix on a singular
 // input, which is what its comment has always promised - the reference's version
 // returns identity instead, and changing Whale's return would be a
 // behaviour change beyond the port;
 // * the threshold defaults to 0, which adds no restriction, so the reported
 // outcome is exactly the old one. the reference's default is its own epsilon.
 // A caller that wants to reject ill-conditioned matrices passes a larger
 // threshold; a caller that wants to accept them cannot loosen the pivot
 // floor below kInversePivotFloor, which is documented as the accept rule.

 // The smallest pivot the elimination accepts lives at namespace scope as
 // kInversePivotFloor; a pivot below it is the singular case, unchanged from
 // before this port.

 // Gauss-Jordan inverse. Returns a zero matrix if the matrix is singular.
    [[nodiscard]] Mat4 inverse() const {
        bool succeeded = false;
        return inverse(succeeded, 0.0f);
    }

 // Gauss-Jordan inverse that reports whether the matrix was invertible, and
 // tightens the test to |det| >= `determinant_threshold` on top of the pivot
 // floor. `succeeded` is written on every return. On failure the result is a
 // zero matrix, exactly as the no-argument overload returns.
    [[nodiscard]] Mat4 inverse(bool& succeeded, f32 determinant_threshold = 0.0f) const {
        f32 a[4][8]{};
        for (usize row = 0; row < 4; ++row) {
            for (usize column = 0; column < 4; ++column) {
                a[row][column] = m[column * 4 + row];
            }
            a[row][4 + row] = 1.0f;
        }

 // The pivot product is the determinant under partial pivoting. Row swaps
 // flip its sign, which the magnitude comparison below discards.
        f32 determinant = 1.0f;
        for (usize column = 0; column < 4; ++column) {
            usize pivot_row = column;
            f32 pivot_value = std::fabs(a[pivot_row][column]);
            for (usize row = column + 1; row < 4; ++row) {
                const f32 candidate = std::fabs(a[row][column]);
                if (candidate > pivot_value) {
                    pivot_value = candidate;
                    pivot_row = row;
                }
            }

 // A non-finite pivot cannot be compared against the floor, and a
 // comparison with NaN is false, so it is tested for explicitly. the reference's
 // determinant comparison has the same effect (its `Abs(det) >= tol`
 // is false for a NaN determinant).
            if (!std::isfinite(pivot_value) || pivot_value < kInversePivotFloor) {
                succeeded = false;
                return Mat4{};
            }

            if (pivot_row != column) {
                determinant = -determinant;
                for (usize k = 0; k < 8; ++k) {
                    std::swap(a[pivot_row][k], a[column][k]);
                }
            }

            determinant *= a[column][column];
            const f32 inverse_pivot = 1.0f / a[column][column];
            for (usize k = 0; k < 8; ++k) {
                a[column][k] *= inverse_pivot;
            }

            for (usize row = 0; row < 4; ++row) {
                if (row == column) {
                    continue;
                }
                const f32 factor = a[row][column];
                if (factor == 0.0f) {
                    continue;
                }
                for (usize k = 0; k < 8; ++k) {
                    a[row][k] -= factor * a[column][k];
                }
            }
        }

        if (!std::isfinite(determinant) ||
            std::fabs(determinant) < determinant_threshold) {
            succeeded = false;
            return Mat4{};
        }

        succeeded = true;
        Mat4 result;
        for (usize row = 0; row < 4; ++row) {
            for (usize column = 0; column < 4; ++column) {
                result.m[column * 4 + row] = a[row][4 + column];
            }
        }
        return result;
    }
};

} // namespace whale
