// RelativeIKOp corrected the reference rotation delta operand
// order from `current * initial^-1` to `initial^-1 * current`. Opt-in so v1
// retargeting stays bit-identical.

#include "test_framework.h"
#include "whale/animation/Retarget.h"

using namespace whale;
using namespace whale::anim;

TEST_CASE(ik_retarget_ref_delta_order_is_opt_in) {
    IkRetargeter retarget;
    CHECK(!retarget.ref_delta_operand_order());
    retarget.set_ref_delta_operand_order(true);
    CHECK(retarget.ref_delta_operand_order());
    retarget.set_ref_delta_operand_order(false);
    CHECK(!retarget.ref_delta_operand_order());
}

TEST_CASE(ik_retarget_ref_delta_order_quaternion_semantics) {
    // Non-commuting rotations demonstrate why the operand order matters. The
    // two constructions are measurably different quaternions unless the
    // reference rotation is identity.
    const Quat initial = Quat::from_axis_angle(Vec3{0.0f, 1.0f, 0.0f}, 0.9f);
    const Quat current = Quat::from_axis_angle(Vec3{1.0f, 0.0f, 0.0f}, 0.7f);
    const Quat v1 = (current * initial.conjugate()).normalized();
    const Quat corrected = (initial.conjugate() * current).normalized();
    CHECK(std::fabs(v1.dot(corrected)) < 0.999f);
    CHECK_NEAR(v1.length(), 1.0, 1.0e-5);
    CHECK_NEAR(corrected.length(), 1.0, 1.0e-5);
}
