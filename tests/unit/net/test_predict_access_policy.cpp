#include "test_framework.h"
#include "whale/net/OverrideWriteChain.h"

#include <limits>

using namespace whale;
using namespace whale::net;



// Exercises the per-instance predict-access policy guard: default Proceed,
// cvar clamping, scope save/restore, nesting, in-flight policy stability, and
// read/write selection.

TEST_CASE(net_predict_access_policy_defaults_to_proceed) {
    PredictAccessPolicyGuard guard;

    CHECK(guard.read_policy() == PredictAccessPolicy::Proceed);
    CHECK(guard.write_policy() == PredictAccessPolicy::Proceed);
    CHECK(guard.check_access(false) == PredictAccessPolicy::Proceed);
    CHECK(guard.check_access(true) == PredictAccessPolicy::Proceed);

    // Enum values are stable and match the scale.
    CHECK(static_cast<u8>(PredictAccessPolicy::Proceed) == 0u);
    CHECK(static_cast<u8>(PredictAccessPolicy::Warn) == 1u);
    CHECK(static_cast<u8>(PredictAccessPolicy::Skip) == 2u);
    CHECK(static_cast<u8>(PredictAccessPolicy::Abort) == 3u);
    CHECK(static_cast<u8>(PredictAccessPolicy::RuntimeError) == 4u);
    CHECK(kDefaultPredictAccessCvar == 4);
}

TEST_CASE(net_predict_access_policy_every_cvar_value) {
    const PredictAccessPolicy expected[] = {
        PredictAccessPolicy::Proceed,
        PredictAccessPolicy::Warn,
        PredictAccessPolicy::Skip,
        PredictAccessPolicy::Abort,
        PredictAccessPolicy::RuntimeError,
    };

    for (i32 cvar = 0; cvar <= 4; ++cvar) {
        PredictAccessPolicyGuard guard;
        guard.begin_simulation(cvar, cvar);
        CHECK(guard.read_policy() == expected[cvar]);
        CHECK(guard.write_policy() == expected[cvar]);
        guard.end_simulation();
        CHECK(guard.read_policy() == PredictAccessPolicy::Proceed);
        CHECK(guard.write_policy() == PredictAccessPolicy::Proceed);
    }
}

TEST_CASE(net_predict_access_policy_clamps_out_of_range_cvars) {
    PredictAccessPolicyGuard guard;

    // Negative clamps to Proceed (0), large clamps to RuntimeError (4).
    guard.begin_simulation(-5, 99);
    CHECK(guard.read_policy() == PredictAccessPolicy::Proceed);
    CHECK(guard.write_policy() == PredictAccessPolicy::RuntimeError);

    // Integer extremes clamp to the same endpoints.
    guard.begin_simulation(std::numeric_limits<i32>::min(), std::numeric_limits<i32>::max());
    CHECK(guard.read_policy() == PredictAccessPolicy::Proceed);
    CHECK(guard.write_policy() == PredictAccessPolicy::RuntimeError);

    guard.end_simulation(); // restores the -5/99 scope
    CHECK(guard.read_policy() == PredictAccessPolicy::Proceed);
    CHECK(guard.write_policy() == PredictAccessPolicy::RuntimeError);
    guard.end_simulation(); // restores the defaults
    CHECK(guard.read_policy() == PredictAccessPolicy::Proceed);
    CHECK(guard.write_policy() == PredictAccessPolicy::Proceed);
}

TEST_CASE(net_predict_access_policy_saves_and_restores) {
    PredictAccessPolicyGuard guard;

    guard.begin_simulation(1, 2);
    CHECK(guard.read_policy() == PredictAccessPolicy::Warn);
    CHECK(guard.write_policy() == PredictAccessPolicy::Skip);
    CHECK(guard.check_access(false) == PredictAccessPolicy::Warn);
    CHECK(guard.check_access(true) == PredictAccessPolicy::Skip);

    guard.end_simulation();
    CHECK(guard.read_policy() == PredictAccessPolicy::Proceed);
    CHECK(guard.write_policy() == PredictAccessPolicy::Proceed);
    CHECK(guard.check_access(false) == PredictAccessPolicy::Proceed);
    CHECK(guard.check_access(true) == PredictAccessPolicy::Proceed);

    // An unmatched end_simulation is a no-op.
    guard.end_simulation();
    CHECK(guard.read_policy() == PredictAccessPolicy::Proceed);
    CHECK(guard.write_policy() == PredictAccessPolicy::Proceed);
}

TEST_CASE(net_predict_access_policy_nested_scopes_restore_in_order) {
    PredictAccessPolicyGuard guard;

    guard.begin_simulation(1, 1); // outer: Warn / Warn
    CHECK(guard.read_policy() == PredictAccessPolicy::Warn);
    CHECK(guard.write_policy() == PredictAccessPolicy::Warn);

    guard.begin_simulation(3, 4); // inner: Abort / RuntimeError
    CHECK(guard.read_policy() == PredictAccessPolicy::Abort);
    CHECK(guard.write_policy() == PredictAccessPolicy::RuntimeError);

    guard.end_simulation(); // back to outer
    CHECK(guard.read_policy() == PredictAccessPolicy::Warn);
    CHECK(guard.write_policy() == PredictAccessPolicy::Warn);

    guard.end_simulation(); // back to defaults
    CHECK(guard.read_policy() == PredictAccessPolicy::Proceed);
    CHECK(guard.write_policy() == PredictAccessPolicy::Proceed);
}

TEST_CASE(net_predict_access_policy_cvars_fixed_for_in_flight_scope) {
    PredictAccessPolicyGuard guard;

    i32 read_cvar = 2;
    i32 write_cvar = 3;
    guard.begin_simulation(read_cvar, write_cvar);

    // "Change the cvars" mid-simulation. The scope already captured them, so
    // the active policy must not change until the scope ends.
    read_cvar = 0;
    write_cvar = 4;
    CHECK(guard.read_policy() == PredictAccessPolicy::Skip);
    CHECK(guard.write_policy() == PredictAccessPolicy::Abort);
    CHECK(guard.check_access(false) == PredictAccessPolicy::Skip);
    CHECK(guard.check_access(true) == PredictAccessPolicy::Abort);

    guard.end_simulation();

    // A later scope observes the new cvar values.
    guard.begin_simulation(read_cvar, write_cvar);
    CHECK(guard.read_policy() == PredictAccessPolicy::Proceed);
    CHECK(guard.write_policy() == PredictAccessPolicy::RuntimeError);
    guard.end_simulation();
}

TEST_CASE(net_predict_access_policy_is_per_instance) {
    PredictAccessPolicyGuard first;
    PredictAccessPolicyGuard second;

    first.begin_simulation(4, 4);
    CHECK(first.read_policy() == PredictAccessPolicy::RuntimeError);
    CHECK(first.write_policy() == PredictAccessPolicy::RuntimeError);

    // Another instance is independent: no process-wide global state.
    CHECK(second.read_policy() == PredictAccessPolicy::Proceed);
    CHECK(second.write_policy() == PredictAccessPolicy::Proceed);
    CHECK(second.check_access(false) == PredictAccessPolicy::Proceed);
    CHECK(second.check_access(true) == PredictAccessPolicy::Proceed);

    first.end_simulation();
    CHECK(first.read_policy() == PredictAccessPolicy::Proceed);
}
