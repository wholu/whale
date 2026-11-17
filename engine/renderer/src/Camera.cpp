#include "whale/renderer/Camera.h"

#include "whale/math/Math.h"

#include <algorithm>
#include <cmath>

namespace whale::renderer {
namespace {

constexpr f32 kMaxPitch = 1.5533430342749532f; // 89 degrees

} // namespace

Camera::Camera() = default;

void Camera::set_position(const Vec3& position) {
    position_ = position;
}

const Vec3& Camera::position() const {
    return position_;
}

void Camera::set_orientation(f32 yaw_radians, f32 pitch_radians) {
    yaw_ = yaw_radians;
    pitch_ = std::clamp(pitch_radians, -kMaxPitch, kMaxPitch);
}

f32 Camera::yaw() const {
    return yaw_;
}
f32 Camera::pitch() const {
    return pitch_;
}

void Camera::look(f32 delta_x, f32 delta_y, f32 sensitivity) {
    yaw_ += delta_x * sensitivity;
    pitch_ = std::clamp(pitch_ - delta_y * sensitivity, -kMaxPitch, kMaxPitch);
}

void Camera::move(const Vec3& local_direction, f32 distance) {
    const Vec3 offset =
        right() * local_direction.x + up() * local_direction.y + forward() * local_direction.z;
    position_ += offset * distance;
}

Vec3 Camera::forward() const {
    const f32 cos_pitch = std::cos(pitch_);
    return {std::sin(yaw_) * cos_pitch, std::sin(pitch_), -std::cos(yaw_) * cos_pitch};
}

Vec3 Camera::right() const {
    return {std::cos(yaw_), 0.0f, std::sin(yaw_)};
}

Vec3 Camera::up() const {
    return cross(right(), forward());
}

void Camera::set_perspective(f32 field_of_view_y_degrees, f32 near_plane, f32 far_plane) {
    WHALE_ASSERT(field_of_view_y_degrees > 0.0f && field_of_view_y_degrees < 180.0f, "Invalid field of view");
    WHALE_ASSERT(near_plane > 0.0f && far_plane > near_plane, "Invalid near/far planes");
    field_of_view_y_degrees_ = field_of_view_y_degrees;
    near_plane_ = near_plane;
    far_plane_ = far_plane;
}

f32 Camera::field_of_view_y_degrees() const {
    return field_of_view_y_degrees_;
}
f32 Camera::near_plane() const {
    return near_plane_;
}
f32 Camera::far_plane() const {
    return far_plane_;
}

Mat4 Camera::view() const {
    return Mat4::look_at_rh(position_, position_ + forward(), Vec3::unit_y());
}

Mat4 Camera::projection(f32 aspect_ratio) const {
    return Mat4::perspective_rh_zo(field_of_view_y_degrees_ * (kPi / 180.0f), aspect_ratio, near_plane_,
                                   far_plane_);
}

Mat4 Camera::view_projection(f32 aspect_ratio) const {
    return projection(aspect_ratio) * view();
}

} // namespace whale::renderer
