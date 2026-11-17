#include "whale/particles/ParticleCurve.h"
#include "test_framework.h"

#include <cmath>
#include <limits>

using namespace whale;
using namespace whale::particles;

TEST_CASE(particle_curve_linear_and_clamp) {
    ScalarCurve curve;
    curve.keys() = {{0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 10.0f, 0.0f, 0.0f}};

    CHECK(curve.valid());
    CHECK_NEAR(curve.eval(-1.0f), 0.0, 1.0e-6);
    CHECK_NEAR(curve.eval(0.0f), 0.0, 1.0e-6);
    CHECK_NEAR(curve.eval(0.25f), 2.5, 1.0e-6);
    CHECK_NEAR(curve.eval(0.5f), 5.0, 1.0e-6);
    CHECK_NEAR(curve.eval(1.0f), 10.0, 1.0e-6);
    CHECK_NEAR(curve.eval(2.0f), 10.0, 1.0e-6);

    ScalarCurve empty;
    CHECK(curve.empty() == false);
    CHECK(empty.empty());
    CHECK_NEAR(empty.eval(0.3f), 1.0, 1.0e-6);

    ScalarCurve constant{3.5f};
    CHECK_NEAR(constant.eval(0.0f), 3.5, 1.0e-6);
    CHECK_NEAR(constant.eval(1.0f), 3.5, 1.0e-6);
}

TEST_CASE(particle_curve_interpolation_modes) {
    ScalarCurve curve;
    curve.keys() = {{0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 10.0f, 0.0f, 0.0f}};

    CHECK_NEAR(ScalarCurve(curve).eval(0.5f, CurveInterpolation::Linear), 5.0, 1.0e-6);
    CHECK_NEAR(ScalarCurve(curve).eval(0.5f, CurveInterpolation::Constant), 0.0, 1.0e-6);
    CHECK_NEAR(ScalarCurve(curve).eval(0.5f, CurveInterpolation::Cubic), 5.0, 1.0e-6);
    CHECK_NEAR(ScalarCurve(curve).eval(0.25f, CurveInterpolation::Cubic), 1.5625, 1.0e-5);

    ScalarCurve tangent_curve;
    tangent_curve.keys() = {{0.0f, 0.0f, 0.0f, 10.0f}, {1.0f, 10.0f, 0.0f, 0.0f}};
    // A positive outgoing tangent lifts the midpoint above the straight line.
    CHECK(ScalarCurve(tangent_curve).eval(0.5f, CurveInterpolation::Cubic) > 5.0f);

    const ScalarCurve empty;
    CHECK_NEAR(empty.eval(0.5f, CurveInterpolation::Constant), 1.0, 1.0e-6);
    CHECK(curve_interpolation_valid(CurveInterpolation::Cubic));
    CHECK(curve_interpolation_valid(CurveInterpolation::Constant));
    CHECK(curve_interpolation_valid(CurveInterpolation::Linear));
}

TEST_CASE(particle_curve_normalize_and_validate) {
    ScalarCurve curve;
    curve.keys() = {{0.8f, 3.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f},
                    {0.8f, 4.0f, 0.0f, 0.0f}, {0.4f, 2.0f, 0.0f, 0.0f}};
    curve.normalize();
    REQUIRE(curve.size() == 3);
    CHECK_NEAR(curve.keys()[0].time, 0.0, 1.0e-6);
    CHECK_NEAR(curve.keys()[1].time, 0.4, 1.0e-6);
    CHECK_NEAR(curve.keys()[2].time, 0.8, 1.0e-6);
    // Duplicate time: the last authored key wins.
    CHECK_NEAR(curve.keys()[2].value, 4.0, 1.0e-6);
    CHECK(curve.valid());

    ScalarCurve unsorted;
    unsorted.keys() = {{0.5f, 1.0f, 0.0f, 0.0f}, {0.2f, 2.0f, 0.0f, 0.0f}};
    std::string error;
    CHECK(!unsorted.valid(&error));
    CHECK(!error.empty());

    ScalarCurve out_of_range;
    out_of_range.keys() = {{1.5f, 1.0f, 0.0f, 0.0f}};
    CHECK(!out_of_range.valid());

    ScalarCurve duplicate;
    duplicate.keys() = {{0.5f, 1.0f, 0.0f, 0.0f}, {0.5f, 2.0f, 0.0f, 0.0f}};
    CHECK(!duplicate.valid());

    ScalarCurve not_finite;
    not_finite.keys() = {{0.5f, std::numeric_limits<f32>::quiet_NaN(), 0.0f, 0.0f}};
    CHECK(!not_finite.valid());
}

TEST_CASE(particle_colour_gradient) {
    ColorGradient gradient;
    CHECK_NEAR(gradient.eval(0.5f).x, 1.0, 1.0e-6);
    CHECK_NEAR(gradient.eval(0.5f).w, 1.0, 1.0e-6);

    gradient.keys() = {{0.0f, Vec4{1.0f, 0.0f, 0.0f, 1.0f}},
                       {1.0f, Vec4{0.0f, 0.0f, 1.0f, 0.0f}}};
    CHECK(gradient.valid());
    const Vec4 middle = gradient.eval(0.5f);
    CHECK_NEAR(middle.x, 0.5, 1.0e-6);
    CHECK_NEAR(middle.y, 0.0, 1.0e-6);
    CHECK_NEAR(middle.z, 0.5, 1.0e-6);
    CHECK_NEAR(middle.w, 0.5, 1.0e-6);
    CHECK_NEAR(gradient.eval(-1.0f).x, 1.0, 1.0e-6);
    CHECK_NEAR(gradient.eval(2.0f).z, 1.0, 1.0e-6);

    ColorGradient unsorted;
    unsorted.keys() = {{0.8f, Vec4{0.0f, 0.0f, 0.0f, 1.0f}},
                       {0.2f, Vec4{1.0f, 1.0f, 1.0f, 1.0f}}};
    CHECK(!unsorted.valid());
    unsorted.normalize();
    CHECK(unsorted.valid());
    CHECK_NEAR(unsorted.keys()[0].time, 0.2, 1.0e-6);
}

TEST_CASE(particle_scalar_range) {
    ScalarRange range;
    range.min = 2.0f;
    range.max = 4.0f;
    CHECK_NEAR(range.sample(0.0f), 2.0, 1.0e-6);
    CHECK_NEAR(range.sample(0.5f), 3.0, 1.0e-6);
    CHECK_NEAR(range.sample(1.0f), 4.0, 1.0e-6);
    CHECK_NEAR(range.sample(-1.0f), 2.0, 1.0e-6);
    CHECK_NEAR(range.sample(2.0f), 4.0, 1.0e-6);
    CHECK_NEAR(range.eval(0.0f, 0.5f), 3.0, 1.0e-6);

    range.curve_enabled = true;
    range.curve.keys() = {{0.0f, 0.5f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f, 0.0f}};
    CHECK_NEAR(range.eval(0.0f, 0.5f), 1.5, 1.0e-6);
    CHECK_NEAR(range.eval(0.5f, 0.5f), 0.75, 1.0e-6);
    CHECK_NEAR(range.eval(1.0f, 0.5f), 0.0, 1.0e-6);
}
