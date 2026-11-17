// a shader stage that cannot sample the live exposure buffer
// reads the previous frame's exposure (like the mobile base pass). Whale has no
// GLES, so this verifies the host-side selection rule and its safe fallback.

#include "test_framework.h"
#include "whale/renderer/AutoExposure.h"

#include <limits>

using namespace whale;
using namespace whale::renderer;

TEST_CASE(exposure_previous_frame_pixel_stage_keeps_live) {
    CHECK_NEAR(select_exposure_value(2.0f, 0.5f, ExposureSourceStage::Pixel, true), 2.0, 1.0e-6);
    CHECK_NEAR(select_exposure_value(2.0f, 0.5f, ExposureSourceStage::Pixel, false), 2.0, 1.0e-6);
}

TEST_CASE(exposure_previous_frame_non_pixel_stage_uses_history_when_enabled) {
    CHECK_NEAR(select_exposure_value(2.0f, 0.5f, ExposureSourceStage::NonPixel, false),
               2.0, 1.0e-6);
    CHECK_NEAR(select_exposure_value(2.0f, 0.5f, ExposureSourceStage::NonPixel, true),
               0.5, 1.0e-6);
}

TEST_CASE(exposure_previous_frame_missing_history_falls_back_safely) {
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    CHECK_NEAR(select_exposure_value(2.0f, nan, ExposureSourceStage::NonPixel, true),
               1.0, 1.0e-6);
    CHECK_NEAR(select_exposure_value(2.0f, std::numeric_limits<f32>::infinity(),
                                     ExposureSourceStage::NonPixel, true),
               1.0, 1.0e-6);
}

TEST_CASE(exposure_previous_frame_step_scenario) {
    // A sharp scene-luminance step changes the current exposure; the non-pixel
    // consumer still sees frame N-1's value on the transition frame.
    const f32 previous = 0.18f;
    const f32 current = 1.0f;
    CHECK_NEAR(select_exposure_value(current, previous, ExposureSourceStage::NonPixel, true),
               0.18, 1.0e-6);
    // On the following frame the history advances to the stepped value.
    CHECK_NEAR(select_exposure_value(1.0f, current, ExposureSourceStage::NonPixel, true),
               1.0, 1.0e-6);
}
