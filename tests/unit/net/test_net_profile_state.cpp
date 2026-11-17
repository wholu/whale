// NETPROFILE STATUS readback and the AUTOSTOP stop log line.
// The interesting property is snapshot isolation: a state read before a stop
// must keep describing the tracking session that was active at read time.

#include "test_framework.h"
#include "whale/net/NetProfileState.h"

#include <string>

using namespace whale::net;

TEST_CASE(net_profile_state_snapshot_is_isolated) {
    NetProfileRecorder recorder;
    auto state = recorder.state();
    CHECK(!state.available);
    CHECK(!state.tracking_enabled);
    CHECK(state.session_file.empty());

    recorder.begin("session-a.netprofile");
    CHECK(recorder.tracking());
    state = recorder.state();
    CHECK(state.available);
    CHECK(state.tracking_enabled);
    CHECK(state.session_file == "session-a.netprofile");

    // A snapshot taken while tracking must not change when the session ends.
    const auto during = recorder.state();
    recorder.end();
    CHECK(during.tracking_enabled);
    CHECK(during.session_file == "session-a.netprofile");
    const auto after = recorder.state();
    CHECK(!after.tracking_enabled);
    CHECK(after.session_file == "session-a.netprofile"); // last file retained

    recorder.reset();
    const auto reset = recorder.state();
    CHECK(!reset.available);
    CHECK(reset.session_file.empty());
}

TEST_CASE(net_profile_state_autostop_fires_once_per_session) {
    NetProfileRecorder recorder;
    recorder.begin("one.netprofile");
    CHECK(!recorder.consume_autostop()); // still tracking
    recorder.end();
    CHECK(recorder.consume_autostop());
    CHECK(!recorder.consume_autostop()); // no duplicate stop line

    // A second session gets its own autostop transition.
    recorder.begin("two.netprofile");
    CHECK(!recorder.consume_autostop());
    recorder.end();
    CHECK(recorder.consume_autostop());

    // end() while already stopped does not queue another stop line.
    recorder.end();
    CHECK(!recorder.consume_autostop());

    // reset clears a pending stop line as well.
    recorder.begin("three.netprofile");
    recorder.end();
    recorder.reset();
    CHECK(!recorder.consume_autostop());
}

TEST_CASE(net_profile_state_generation_counts_transitions) {
    NetProfileRecorder recorder;
    CHECK(recorder.generation() == 0u);
    recorder.begin("a");
    recorder.end();
    recorder.begin("b");
    recorder.reset();
    CHECK(recorder.generation() == 4u);
}
