#include "whale/renderer/Stereo.h"
#include "test_framework.h"

#include <string_view>

using namespace whale;

namespace {

rhi::DeviceCapabilities vr_device() {
    rhi::DeviceCapabilities caps;
    caps.multiview = true;
    caps.max_multiview_view_count = 2;
    return caps;
}

renderer::Camera test_camera() {
    renderer::Camera camera;
    camera.set_position({1.0f, 2.0f, 3.0f});
    camera.set_orientation(0.4f, -0.2f);
    camera.set_perspective(90.0f, 0.1f, 100.0f);
    return camera;
}

bool matrices_equal(const Mat4& a, const Mat4& b) {
    for (u32 index = 0; index < 16; ++index) {
        if (a.m[index] != b.m[index]) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST_CASE(stereo_disabled_by_default) {
    const renderer::StereoStatus status =
        renderer::evaluate_stereo(FeatureFlags::desktop(), CompiledFeatures{}, vr_device());
    CHECK(!status.enabled());
    CHECK(std::string_view(status.reason()) == "vr stereo not requested");
}

TEST_CASE(stereo_requires_compile_and_multiview) {
    const CompiledFeatures compiled;
    renderer::StereoStatus status =
        renderer::evaluate_stereo(FeatureFlags::vr(), compiled, vr_device());
    if (compiled.vr_stereo) {
        CHECK(status.enabled());
        CHECK(std::string_view(status.reason()) == "enabled");
    } else {
        CHECK(!status.enabled());
        CHECK(std::string_view(status.reason()) == "vr stereo not compiled in");
    }

    rhi::DeviceCapabilities without_multiview;
    status = renderer::evaluate_stereo(FeatureFlags::vr(), compiled, without_multiview);
    CHECK(!status.enabled());
    CHECK(std::string_view(status.reason()) == "multiview is not supported");

    rhi::DeviceCapabilities one_view;
    one_view.multiview = true;
    one_view.max_multiview_view_count = 1;
    status = renderer::evaluate_stereo(FeatureFlags::vr(), compiled, one_view);
    CHECK(!status.enabled());
    CHECK(std::string_view(status.reason()) == "not enough multiview views");
}

TEST_CASE(stereo_views_are_parallel_and_symmetric) {
    const renderer::Camera camera = test_camera();
    renderer::StereoConfig config;
    config.interpupillary_distance = 0.064f;

    const renderer::StereoViews views = renderer::compute_stereo_views(camera, 16.0f / 9.0f, config);
    REQUIRE(views.view_count == renderer::kEyeCount);
    CHECK(views.stereo);
    CHECK(views.head_position.x == camera.position().x);
    CHECK(views.head_position.y == camera.position().y);
    CHECK(views.head_position.z == camera.position().z);

    const renderer::StereoView& left = views.views[0];
    const renderer::StereoView& right = views.views[1];
    CHECK(left.valid);
    CHECK(right.valid);
    CHECK(left.eye == renderer::Eye::Left);
    CHECK(right.eye == renderer::Eye::Right);

    // Eyes sit on the camera's right axis, half the IPD to either side.
    CHECK_NEAR(distance(left.position, right.position), 0.064, 1e-5);
    CHECK_NEAR(distance(left.position, camera.position()), 0.032, 1e-5);
    CHECK_NEAR(distance(right.position, camera.position()), 0.032, 1e-5);
    const Vec3 midpoint = (left.position + right.position) * 0.5f;
    CHECK_NEAR(distance(midpoint, camera.position()), 0.0, 1e-6);

    // Both eyes keep the mono orientation; the view matrix is exactly the look-at
    // built from the offset position and the shared forward vector.
    const Mat4 expected_left_view =
        Mat4::look_at_rh(left.position, left.position + camera.forward(), Vec3::unit_y());
    const Mat4 expected_right_view =
        Mat4::look_at_rh(right.position, right.position + camera.forward(), Vec3::unit_y());
    CHECK(matrices_equal(left.view, expected_left_view));
    CHECK(matrices_equal(right.view, expected_right_view));
    CHECK(matrices_equal(left.view_projection, left.projection * left.view));
    CHECK(matrices_equal(right.view_projection, right.projection * right.view));
}

TEST_CASE(stereo_eye_height_and_mono_fallback) {
    const renderer::Camera camera = test_camera();
    renderer::StereoConfig config;
    config.eye_height_offset = 0.25f;

    renderer::StereoViews views = renderer::compute_stereo_views(camera, 16.0f / 9.0f, config);
    REQUIRE(views.view_count == 2);
    CHECK_NEAR(views.views[0].position.y, camera.position().y + 0.25f, 1e-6);
    CHECK_NEAR(views.views[1].position.y, camera.position().y + 0.25f, 1e-6);

    config.force_mono = true;
    views = renderer::compute_stereo_views(camera, 16.0f / 9.0f, config);
    REQUIRE(views.view_count == 1);
    CHECK(!views.stereo);
    CHECK(views.views[0].valid);
    CHECK(views.views[0].position.x == camera.position().x);
    CHECK(views.views[0].position.y == camera.position().y);
    CHECK(views.views[0].position.z == camera.position().z);
    CHECK(matrices_equal(views.views[0].view, camera.view()));
    CHECK(matrices_equal(views.views[0].projection, camera.projection(16.0f / 9.0f)));

    const renderer::StereoViews repeat = renderer::compute_stereo_views(camera, 16.0f / 9.0f, config);
    CHECK(matrices_equal(views.views[0].view_projection, repeat.views[0].view_projection));
}
