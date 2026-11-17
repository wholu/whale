// whale::clamp() is the helper every module reaches for before narrowing a value into an index, a
// shader constant or a texture coordinate, and the project's convention at those boundaries is
// that a non-finite input fails safe instead of propagating (see the CPU ray tracer, the Glint
// volume sampler and the sprout height field). The helper used to be written as two ordered
// comparisons, and NaN fails both of them, so it passed straight through.

#include "whale/math/Math.h"

#include "test_framework.h"

#include <cmath>
#include <limits>

using namespace whale;

TEST_CASE(math_clamp_maps_a_non_finite_value_to_the_low_edge) {
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    CHECK(clamp(nan, 0.0f, 1.0f) == 0.0f);
    CHECK(clamp(nan, -2.0f, -1.0f) == -2.0f);
    CHECK(clamp(nan, 1.0f, 3.0f) == 1.0f);

    // Behaviour the rest of the engine depends on must not change.
    CHECK(clamp(0.5f, 0.0f, 1.0f) == 0.5f);
    CHECK(clamp(-1.0f, 0.0f, 1.0f) == 0.0f);
    CHECK(clamp(2.0f, 0.0f, 1.0f) == 1.0f);
    CHECK(clamp(0.0f, 0.0f, 1.0f) == 0.0f);
    CHECK(clamp(1.0f, 0.0f, 1.0f) == 1.0f);
    CHECK(clamp(std::numeric_limits<f32>::infinity(), 0.0f, 1.0f) == 1.0f);
    CHECK(clamp(-std::numeric_limits<f32>::infinity(), 0.0f, 1.0f) == 0.0f);

    // The integral overloads are the same template and must keep working.
    CHECK(clamp(5, 0, 3) == 3);
    CHECK(clamp(-5, 0, 3) == 0);
    CHECK(clamp(2, 0, 3) == 2);
}

TEST_CASE(math_max_value_keeps_the_finite_operand_when_the_other_is_nan) {
    // max_value(a, b) is `a > b ? a : b`, so the first argument is the one that absorbs a NaN.
    // Callers write max_value(value, floor) for exactly that reason; this pins the direction.
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    CHECK(max_value(nan, 1.0f) == 1.0f);
    CHECK(min_value(nan, 1.0f) == 1.0f);
}
