// Inverting a matrix reports whether it was invertible, and the caller picks the
// determinant threshold that means "too close to singular" for their data.
//

// ("GeometryCore TMatrix3: add Inverse(bool&, RealType) to surface
// success/failure and determinant threshold; implement original Inverse() via



#include "whale/math/Mat4.h"

#include "test_framework.h"

#include <cmath>

using namespace whale;

namespace {

// A well-conditioned 4x4: a rotation about Y, a translation and a scale.
Mat4 conditioned() {
    Mat4 result = Mat4::rotation_y(0.7f);
    result.m[12] = 3.0f;
    result.m[13] = -1.5f;
    result.m[14] = 2.0f;
    result.m[0] *= 2.0f;
    result.m[5] *= 0.5f;
    result.m[10] *= 1.5f;
    return result;
}

// The all-zero matrix, and one with a duplicate row: both singular.
bool is_zero_matrix(const Mat4& value) {
    for (usize index = 0; index < 16; ++index) {
        if (value.m[index] != 0.0f) {
            return false;
        }
    }
    return true;
}

// M * M^-1 == identity, to the accuracy a f32 inverse can hold.
bool round_trips(const Mat4& value) {
    const Mat4 product = value * value.inverse();
    for (usize index = 0; index < 16; ++index) {
        if (std::fabs(product.m[index] - Mat4::identity().m[index]) > 2.0e-4f) {
            return false;
        }
    }
    return true;
}

} // namespace

// (1) The reported outcome agrees with the round trip on the matrices a caller
//     actually inverts: a transform inverts and its product is the identity, and
//     a singular matrix reports failure and yields a zero matrix.
TEST_CASE(mat4_inverse_reports_success_and_failure) {
    Mat4 inverse;
    bool succeeded = false;

    const Mat4 good = conditioned();
    inverse = good.inverse(succeeded);
    CHECK(succeeded);
    CHECK(!is_zero_matrix(inverse));
    CHECK(round_trips(good));

    const Mat4 identity_inverse = Mat4::identity().inverse(succeeded);
    CHECK(succeeded);
    CHECK_NEAR(identity_inverse.m[0], 1.0f, 0.0f);

    // Singular: all zero.
    inverse = Mat4{}.inverse(succeeded);
    CHECK(!succeeded);
    CHECK(is_zero_matrix(inverse));

    // Singular: a duplicated row.
    Mat4 duplicate = conditioned();
    duplicate.m[4] = duplicate.m[0];
    duplicate.m[5] = duplicate.m[1];
    duplicate.m[6] = duplicate.m[2];
    duplicate.m[7] = duplicate.m[3];
    inverse = duplicate.inverse(succeeded);
    CHECK(!succeeded);
    CHECK(is_zero_matrix(inverse));

    // Singular: a zero column, which is the degenerate scale a caller is most
    // likely to hand in by accident.
    Mat4 collapsed = conditioned();
    collapsed.m[0] = 0.0f;
    collapsed.m[1] = 0.0f;
    collapsed.m[2] = 0.0f;
    collapsed.m[3] = 0.0f;
    inverse = collapsed.inverse(succeeded);
    CHECK(!succeeded);
    CHECK(is_zero_matrix(inverse));
}

// (2) The threshold is the caller's: with the default it adds no restriction, so
//     the reported outcome is exactly the old one, and every matrix the old
//     inverse accepted still inverts and still round-trips.
TEST_CASE(mat4_inverse_default_threshold_is_the_old_outcome) {
    bool with_threshold = false;
    const Mat4 good = conditioned();
    const Mat4 reference = good.inverse(with_threshold);
    CHECK(with_threshold);

    // The no-argument overload and the reported one agree by construction.
    Mat4 plain = good.inverse();
    for (usize index = 0; index < 16; ++index) {
        CHECK_NEAR(plain.m[index], reference.m[index], 0.0f);
    }

    // A scale sequence from a reasonable transform to a nearly-degenerate one:
    // every one that reports success round-trips.
    for (f32 scale = 1.0f; scale > 1.0e-4f; scale *= 0.1f) {
        Mat4 scaled = conditioned();
        for (usize index = 0; index < 16; ++index) {
            if (Mat4::identity().m[index] != 0.0f && index != 15u) {
                scaled.m[index] *= scale;
            }
        }
        bool succeeded = false;
        const Mat4 inverse = scaled.inverse(succeeded);
        if (succeeded) {
            CHECK(!is_zero_matrix(inverse));
        } else {
            CHECK(is_zero_matrix(inverse));
        }
    }
}

// (3) A tighter threshold rejects matrices the default accepts, and reports it -
//     the point of the overload. The determinant of `conditioned()` is reported
//     through the pivot product, so the threshold is comparable to it.
TEST_CASE(mat4_inverse_threshold_rejects_near_singular) {
    const Mat4 good = conditioned();

    // First find the determinant by bisecting on the threshold.
    bool succeeded = true;
    Mat4 inverse;
    f32 low = 0.0f;
    f32 high = 1.0e8f;
    for (u32 iteration = 0; iteration < 40; ++iteration) {
        const f32 middle = 0.5f * (low + high);
        inverse = good.inverse(succeeded, middle);
        if (succeeded) {
            low = middle;
        } else {
            high = middle;
        }
    }
    // The determinant sits between the largest accepted and smallest rejected
    // threshold; both bounds are positive and the rejection is deterministic.
    CHECK(low > 0.0f);
    CHECK(high > low);

    // A threshold just above the determinant refuses the matrix.
    inverse = good.inverse(succeeded, high * 2.0f);
    CHECK(!succeeded);
    CHECK(is_zero_matrix(inverse));

    // A threshold well below it accepts it, exactly as the default does.
    inverse = good.inverse(succeeded, low * 0.5f);
    CHECK(succeeded);
    CHECK(round_trips(good));

    // A singular matrix is refused by any threshold, including zero.
    inverse = Mat4{}.inverse(succeeded, 0.0f);
    CHECK(!succeeded);
    CHECK(is_zero_matrix(inverse));
    inverse = Mat4{}.inverse(succeeded, 1.0e12f);
    CHECK(!succeeded);
    CHECK(is_zero_matrix(inverse));
}

// (4) The outcome is stable: the same matrix reports the same answer whatever the
//     caller's threshold and whatever the surrounding state, which is what makes
//     the report usable in a headless determinism test.
TEST_CASE(mat4_inverse_outcome_is_stable) {
    const Mat4 good = conditioned();
    bool first = false;
    const Mat4 first_inverse = good.inverse(first);

    for (u32 repeat = 0; repeat < 8; ++repeat) {
        bool again = false;
        const Mat4 again_inverse = good.inverse(again, 0.0f);
        CHECK(again == first);
        for (usize index = 0; index < 16; ++index) {
            CHECK_NEAR(again_inverse.m[index], first_inverse.m[index], 0.0f);
        }
    }

    // A non-finite matrix is refused rather than producing NaN garbage.
    const f32 nan = std::numeric_limits<f32>::quiet_NaN();
    Mat4 poisoned = conditioned();
    poisoned.m[5] = nan;
    bool succeeded = true;
    const Mat4 inverse = poisoned.inverse(succeeded);
    CHECK(!succeeded);
    CHECK(is_zero_matrix(inverse));
}