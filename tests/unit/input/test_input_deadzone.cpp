#include "whale/input/InputSource.h"
#include "test_framework.h"

#include <cmath>

using namespace whale;
using namespace whale::input;

TEST_CASE(input_deadzone_1d_remap) {
    CHECK_NEAR(apply_deadzone_1d(0.0f, 0.2f, 0.8f), 0.0, 1.0e-6);
    CHECK_NEAR(apply_deadzone_1d(0.1f, 0.2f, 0.8f), 0.0, 1.0e-6);
    CHECK_NEAR(apply_deadzone_1d(0.2f, 0.2f, 0.8f), 0.0, 1.0e-6);
    CHECK_NEAR(apply_deadzone_1d(0.5f, 0.2f, 0.8f), 0.5, 1.0e-6);
    CHECK_NEAR(apply_deadzone_1d(0.8f, 0.2f, 0.8f), 1.0, 1.0e-6);
    CHECK_NEAR(apply_deadzone_1d(1.0f, 0.2f, 0.8f), 1.0, 1.0e-6);
    CHECK_NEAR(apply_deadzone_1d(-0.5f, 0.2f, 0.8f), -0.5, 1.0e-6);
    CHECK_NEAR(apply_deadzone_1d(-2.0f, 0.2f, 0.8f), -1.0, 1.0e-6);
}

TEST_CASE(input_deadzone_1d_invalid_range_is_clamped) {
    // Degenerate ranges must not divide by zero.
    CHECK_NEAR(apply_deadzone_1d(0.7f, 0.6f, 0.4f), 1.0, 1.0e-6);
    CHECK_NEAR(apply_deadzone_1d(0.5f, 0.6f, 0.4f), 0.0, 1.0e-6);
    CHECK_NEAR(apply_deadzone_1d(0.0f, -1.0f, -2.0f), 0.0, 1.0e-6);
}

TEST_CASE(input_deadzone_radial_preserves_direction) {
    const Vec2 value = apply_deadzone_radial({0.3f, 0.0f}, 0.2f, 1.0f);
    CHECK_NEAR(value.x, 0.125, 1.0e-5);
    CHECK_NEAR(value.y, 0.0, 1.0e-6);

    const Vec2 outside = apply_deadzone_radial({2.0f, 0.0f}, 0.2f, 1.0f);
    CHECK_NEAR(outside.x, 1.0, 1.0e-6);
    CHECK_NEAR(outside.y, 0.0, 1.0e-6);

    const Vec2 diagonal = apply_deadzone_radial({0.3f, 0.3f}, 0.2f, 1.0f);
    const f32 length = std::sqrt(diagonal.x * diagonal.x + diagonal.y * diagonal.y);
    CHECK_NEAR(length, (std::sqrt(0.18f) - 0.2f) / 0.8f, 1.0e-5);
    CHECK_NEAR(diagonal.x, diagonal.y, 1.0e-6);

    const Vec2 inside = apply_deadzone_radial({0.1f, -0.1f}, 0.2f, 1.0f);
    CHECK_NEAR(inside.x, 0.0, 1.0e-6);
    CHECK_NEAR(inside.y, 0.0, 1.0e-6);
}

TEST_CASE(input_deadzone_per_axis) {
    const AxisDeadzone deadzone{0.2f, 1.0f, true};
    const Vec2 value = apply_deadzone({0.3f, -0.6f}, deadzone);
    CHECK_NEAR(value.x, 0.125, 1.0e-5);
    CHECK_NEAR(value.y, -0.5, 1.0e-5);

    const AxisDeadzone radial{0.2f, 1.0f, false};
    const Vec2 radial_value = apply_deadzone({0.3f, -0.6f}, radial);
    const f32 length = std::sqrt(0.3f * 0.3f + 0.6f * 0.6f);
    const f32 expected = (length - 0.2f) / 0.8f / length;
    CHECK_NEAR(radial_value.x, 0.3f * expected, 1.0e-5);
    CHECK_NEAR(radial_value.y, -0.6f * expected, 1.0e-5);
}

TEST_CASE(input_smoothing_is_frame_rate_independent) {
    CHECK_NEAR(smooth_value(0.0f, 1.0f, 0.0f, 0.016f), 1.0, 1.0e-6);
    CHECK_NEAR(smooth_value(0.0f, 1.0f, 1.0f, 0.1f), 1.0 - std::exp(-0.1f), 1.0e-6);
    CHECK_NEAR(smooth_value(1.0f, 1.0f, 0.5f, 0.1f), 1.0, 1.0e-6);

    // Two 0.05s steps should give the same result as one 0.1s step.
    const f32 first = smooth_value(0.0f, 1.0f, 1.0f, 0.05f);
    const f32 two_steps = smooth_value(first, 1.0f, 1.0f, 0.05f);
    const f32 one_step = smooth_value(0.0f, 1.0f, 1.0f, 0.1f);
    CHECK_NEAR(two_steps, one_step, 1.0e-5);

    const Vec2 vector = smooth_value(Vec2{}, Vec2{1.0f, -1.0f}, 1.0f, 0.1f);
    CHECK_NEAR(vector.x, 1.0 - std::exp(-0.1f), 1.0e-6);
    CHECK_NEAR(vector.y, -(1.0 - std::exp(-0.1f)), 1.0e-6);
}

TEST_CASE(input_source_helpers_and_display) {
    const InputSource key = InputSource::key(Key::W, 2.0f);
    CHECK(key.kind == SourceKind::Key);
    CHECK(key.code == static_cast<u16>(Key::W));
    CHECK(key.button_like());
    CHECK(key.valid());
    CHECK(key.to_string().find("W") != std::string::npos);

    const InputSource axis = InputSource::gamepad_axis(GamepadAxis::LeftX, 1.0f, 0);
    CHECK(!axis.button_like());
    CHECK(axis.to_string().find("PadLeftX") != std::string::npos);

    const InputSource invalid;
    CHECK(!invalid.valid());
    CHECK(invalid.to_string() == "none");
    CHECK(!InputSource::key(Key::None).valid());
    CHECK(!InputSource::gamepad_axis(GamepadAxis::Count).valid());
    CHECK(!InputSource::mouse_button(MouseButton::Count).valid());
}
