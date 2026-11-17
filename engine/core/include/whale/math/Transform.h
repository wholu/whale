#pragma once

#include "whale/math/Mat4.h"
#include "whale/math/Quat.h"
#include "whale/math/Vec.h"

namespace whale {

// Position, rotation, scale. The local matrix is T * R * S (scale, then rotate, then translate).
struct Transform {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Quat rotation = Quat::identity();
    Vec3 scale{1.0f, 1.0f, 1.0f};

    [[nodiscard]] Mat4 matrix() const {
        return Mat4::translation(position) * rotation.to_mat4() * Mat4::scale(scale);
    }

    [[nodiscard]] Mat4 inverse_matrix() const { return matrix().inverse(); }

    [[nodiscard]] Vec3 transform_point(const Vec3& point) const {
        return matrix().transform_point(point);
    }

    [[nodiscard]] Vec3 transform_direction(const Vec3& direction) const {
        return rotation.rotate(direction * scale);
    }
};

} // namespace whale
