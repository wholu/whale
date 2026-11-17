// The unprojection matrix nine shaders read must exist.
//

// ("GeometryCore TMatrix3: add Inverse(bool&, RealType) to surface success/failure

// This is the third production
// caller of the report it added, after Scene::set_parent_preserve_world and
// renderer::normal_matrix.

#include "whale/renderer/Camera.h"

#include "test_framework.h"

#include <cmath>

using namespace whale;
using namespace whale::renderer;

namespace {

// What the shaders do with the matrix: multiply a clip-space point by it and keep
// the homogeneous coordinate, because the perspective divide is theirs to do.
Vec4 unproject(const Mat4& inverse_view_projection, const Vec4& clip) {
    return inverse_view_projection * clip;
}

bool is_zero(const Mat4& value) {
    for (usize index = 0; index < 16; ++index) {
        if (value.m[index] != 0.0f) {
            return false;
        }
    }
    return true;
}

} // namespace

// (1) A degenerate view-projection must not produce a zero matrix for the shaders
//     to read. A zero projection (all planes zero) and a scale of zero on any axis
//     are the two a caller can produce by accident.
TEST_CASE(camera_unprojection_refuses_a_degenerate_view_projection) {
    const Mat4 zeroed{};
    const Mat4 unprojected_zeroed = unprojection_matrix(zeroed);
    CHECK(!is_zero(unprojected_zeroed));
    CHECK(std::isfinite(unproject(unprojected_zeroed, Vec4{0.5f, 0.5f, 0.5f, 1.0f}).x));

    const Mat4 zero_x = Mat4::scale({0.0f, 1.0f, 1.0f});
    CHECK(!is_zero(unprojection_matrix(zero_x)));

    const Mat4 zero_y = Mat4::scale({1.0f, 0.0f, 1.0f});
    CHECK(!is_zero(unprojection_matrix(zero_y)));

    const Mat4 zero_z = Mat4::scale({1.0f, 1.0f, 0.0f});
    CHECK(!is_zero(unprojection_matrix(zero_z)));

    // The fallback is identity, so a reconstructed point stays at its input
    // instead of collapsing to the origin, and stays finite.
    const Vec4 rebuilt = unproject(unprojection_matrix(zeroed), Vec4{0.25f, -0.5f, 0.75f, 1.0f});
    CHECK_NEAR(rebuilt.x, 0.25f, 1.0e-6f);
    CHECK_NEAR(rebuilt.y, -0.5f, 1.0e-6f);
    CHECK_NEAR(rebuilt.z, 0.75f, 1.0e-6f);
}

// (2) An ordinary camera's view-projection inverts and unprojects correctly, so the
//     refusal did not become the answer for a matrix that has an inverse.
TEST_CASE(camera_unprojection_round_trips_a_real_camera) {
    Camera camera;
    camera.set_position(Vec3{2.0f, 3.0f, -4.0f});
    camera.set_orientation(0.4f, -0.2f);
    camera.set_perspective(60.0f, 0.1f, 1000.0f);
    const Mat4 view_projection = camera.view_projection(16.0f / 9.0f);

    const Mat4 inverse = unprojection_matrix(view_projection);
    CHECK(!is_zero(inverse));

    // A world point, projected then unprojected, comes back where it started.
    const Vec3 world{1.5f, -0.25f, 2.0f};
    const Vec4 clip = view_projection * Vec4(world, 1.0f);
    const Vec4 rebuilt = unproject(inverse, clip);
    const f32 w = rebuilt.w;
    CHECK(std::fabs(w) > 1.0e-6f);
    const Vec3 recovered(rebuilt.x / w, rebuilt.y / w, rebuilt.z / w);
    CHECK_NEAR(recovered.x, world.x, 1.0e-3f);
    CHECK_NEAR(recovered.y, world.y, 1.0e-3f);
    CHECK_NEAR(recovered.z, world.z, 1.0e-3f);

    // And the inverse is the ordinary one, so the fallback did not alter it.
    for (usize index = 0; index < 16; ++index) {
        CHECK_NEAR(inverse.m[index], view_projection.inverse().m[index], 0.0f);
    }
}

// (3) A nearly-degenerate but invertible view-projection is still handled by the
//     ordinary path, so the refusal is not a blanket "small is bad".
TEST_CASE(camera_unprojection_accepts_a_narrow_projection) {
    Camera camera;
    camera.set_perspective(1.0f, 1.0e-4f, 1.0e4f); // a 1:1e8 depth range, tiny fov
    const Mat4 view_projection = camera.view_projection(1.0f);
    const Mat4 inverse = unprojection_matrix(view_projection);
    CHECK(!is_zero(inverse));
    for (usize index = 0; index < 16; ++index) {
        CHECK(std::isfinite(inverse.m[index]));
    }
}