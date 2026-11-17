#pragma once

#include "whale/core/Log.h"
#include "whale/math/Mat4.h"
#include "whale/math/Vec.h"

namespace whale::renderer {

// Perspective camera with a right-handed, Y-up basis and a [0, 1] depth range.
//
// Yaw is measured around +Y and turns right; pitch is measured around the camera's right axis
// and is clamped to avoid the look-at singularity at the poles. The camera looks down -Z when
// yaw and pitch are zero.
class Camera {
public:
    Camera();

    void set_position(const Vec3& position);
    [[nodiscard]] const Vec3& position() const;

    void set_orientation(f32 yaw_radians, f32 pitch_radians);
    [[nodiscard]] f32 yaw() const;
    [[nodiscard]] f32 pitch() const;

    // Adds mouse-style rotation. Positive delta_x turns right, positive delta_y looks down.
    void look(f32 delta_x, f32 delta_y, f32 sensitivity = 0.0025f);

    // Moves along the camera basis. local_direction is (right, up, forward).
    void move(const Vec3& local_direction, f32 distance);

    [[nodiscard]] Vec3 forward() const;
    [[nodiscard]] Vec3 right() const;
    [[nodiscard]] Vec3 up() const;

    // Vertical field of view in degrees, near and far planes in meters.
    void set_perspective(f32 field_of_view_y_degrees, f32 near_plane, f32 far_plane);
    [[nodiscard]] f32 field_of_view_y_degrees() const;
    [[nodiscard]] f32 near_plane() const;
    [[nodiscard]] f32 far_plane() const;

    [[nodiscard]] Mat4 view() const;
    [[nodiscard]] Mat4 projection(f32 aspect_ratio) const;
    [[nodiscard]] Mat4 view_projection(f32 aspect_ratio) const;

private:
    Vec3 position_{0.0f, 0.0f, 3.0f};
    f32 yaw_ = 0.0f;
    f32 pitch_ = 0.0f;
    f32 field_of_view_y_degrees_ = 60.0f;
    f32 near_plane_ = 0.1f;
    f32 far_plane_ = 1000.0f;
};

// The inverse of a view-projection, which nine shaders read to rebuild a world
// position from an NDC coordinate and a depth: deferred lighting, sky, decals,
// lux lighting and resolve, atmosphere skyview, pbr and virtual-texture feedback.
//
// A view-projection with a zero determinant has no inverse, and the inverse then
// answers with a zero matrix - which those shaders multiply a (ndc, depth, 1)
// vector by, so every reconstructed world position collapses to the origin and the
// perspective divide yields nothing usable. Nothing anywhere would say why: the
// frame is simply black or garbled.
//
// Consuming the outcome report
// makes the refusal visible. The fallback is identity, which is the unprojection of
// a transform that neither projects nor views: every reconstructed position stays
// finite instead of collapsing, and the diagnostic names the cause. This is the
// third production caller of that report.
[[nodiscard]] inline Mat4 unprojection_matrix(const Mat4& view_projection) {
    bool invertible = false;
    const Mat4 inverse = view_projection.inverse(invertible);
    if (invertible) {
        return inverse;
    }
    WHALE_LOG_ERROR("renderer.camera",
                    "view-projection is not invertible; using identity for the "
                    "unprojection matrix");
    return Mat4::identity();
}

} // namespace whale::renderer
