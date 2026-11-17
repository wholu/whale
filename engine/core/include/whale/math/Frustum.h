#pragma once

#include "whale/math/AABB.h"
#include "whale/math/Math.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

namespace whale {

struct Plane {
    Vec3 normal{0.0f, 1.0f, 0.0f};
    f32 distance = 0.0f;

    [[nodiscard]] f32 signed_distance(const Vec3& point) const {
        return dot(normal, point) + distance;
    }

    void normalize() {
        const f32 magnitude = length(normal);
        if (magnitude > kEpsilon) {
            const f32 inverse_magnitude = 1.0f / magnitude;
            normal *= inverse_magnitude;
            distance *= inverse_magnitude;
        }
    }
};

// Six planes extracted from a view-projection matrix (Gribb-Hartmann).
// Assumes the engine's [0, 1] depth range.
struct Frustum {
    Plane planes[6]{};

    [[nodiscard]] static Frustum from_view_projection(const Mat4& matrix) {
        const auto row = [&matrix](usize index) {
            return Vec4{matrix.m[index], matrix.m[4 + index], matrix.m[8 + index], matrix.m[12 + index]};
        };

        const Vec4 rows[4] = {row(0), row(1), row(2), row(3)};

        const auto make_plane = [](const Vec4& coefficients) {
            Plane plane;
            plane.normal = coefficients.xyz();
            plane.distance = coefficients.w;
            plane.normalize();
            return plane;
        };

        Frustum frustum;
        frustum.planes[0] = make_plane(rows[3] + rows[0]); // left
        frustum.planes[1] = make_plane(rows[3] - rows[0]); // right
        frustum.planes[2] = make_plane(rows[3] + rows[1]); // bottom
        frustum.planes[3] = make_plane(rows[3] - rows[1]); // top
        frustum.planes[4] = make_plane(rows[2]);           // near
        frustum.planes[5] = make_plane(rows[3] - rows[2]); // far
        return frustum;
    }

    [[nodiscard]] bool intersects(const AABB& box) const {
        for (const Plane& plane : planes) {
            // Positive vertex: the box corner farthest along the plane normal.
            const Vec3 positive{plane.normal.x >= 0.0f ? box.max.x : box.min.x,
                                plane.normal.y >= 0.0f ? box.max.y : box.min.y,
                                plane.normal.z >= 0.0f ? box.max.z : box.min.z};
            if (plane.signed_distance(positive) < 0.0f) {
                return false;
            }
        }
        return true;
    }
};

} // namespace whale
