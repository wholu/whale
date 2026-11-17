#include "whale/editor/Picking.h"

#include "whale/renderer/Camera.h"

#include <algorithm>

namespace whale::editor {

Ray camera_ray(const renderer::Camera& camera, const Vec2& viewport_point,
               const Vec2& viewport_size) {
    if (viewport_size.x <= 1.0f || viewport_size.y <= 1.0f) {
        return Ray{camera.position(), camera.forward()};
    }
    const f32 aspect = viewport_size.x / viewport_size.y;
    const Mat4 inverse_view_projection = camera.view_projection(aspect).inverse();
    return screen_ray(inverse_view_projection, viewport_point, viewport_size);
}

void frame_camera(renderer::Camera& camera, const AABB& bounds) {
    if (!bounds.is_valid()) {
        return;
    }
    const FrameRequest request =
        frame_bounds(bounds, radians(camera.field_of_view_y_degrees()));
    // Preserve yaw/pitch: only slide along the current view axis so the framing gesture
    // never changes the user's orientation.
    const Vec3 position = request.target - camera.forward() * request.distance;
    camera.set_position(position);
}

} // namespace whale::editor
