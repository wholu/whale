#include "whale/scene/Systems.h"

#include "test_framework.h"

#include <string>
#include <vector>

using namespace whale;
using namespace whale::scene;

namespace {

struct Recorder {
    std::vector<std::string> calls;
};

class Probe : public System {
public:
    Probe(Recorder& recorder, std::string name, SystemPhase phase, bool runs = true, bool ok = true)
        : System(std::move(name), phase), recorder_(&recorder), runs_(runs), ok_(ok) {}

    [[nodiscard]] bool should_run() const override { return runs_; }
    [[nodiscard]] bool run() override {
        recorder_->calls.push_back(std::string(name()));
        return ok_;
    }

private:
    Recorder* recorder_;
    bool runs_;
    bool ok_;
};

} // namespace

TEST_CASE(systems_run_in_phase_order_regardless_of_registration) {
    Recorder recorder;
    SystemCollection systems;
    // Registered render-first on purpose: the phase decides, not the insertion.
    REQUIRE(systems.add(std::make_unique<Probe>(recorder, "draw", SystemPhase::Render)));
    REQUIRE(systems.add(std::make_unique<Probe>(recorder, "simulate", SystemPhase::Tick)));
    REQUIRE(systems.add(std::make_unique<Probe>(recorder, "collect", SystemPhase::PrePhysics)));
    REQUIRE(systems.add(std::make_unique<Probe>(recorder, "flush", SystemPhase::PostTick)));

    const SystemRunReport report = systems.run_frame();
    REQUIRE(report.ran == 4u);
    REQUIRE(report.ok());
    const std::vector<std::string> expected{"collect", "simulate", "flush", "draw"};
    REQUIRE(recorder.calls == expected);
    REQUIRE(systems.size(SystemPhase::Render) == 1u);
    REQUIRE(systems.size(SystemPhase::PrePhysics) == 1u);
}

TEST_CASE(systems_keep_insertion_order_inside_a_phase) {
    Recorder recorder;
    SystemCollection systems;
    (void)systems.add(std::make_unique<Probe>(recorder, "a", SystemPhase::Tick));
    (void)systems.add(std::make_unique<Probe>(recorder, "b", SystemPhase::Tick));
    (void)systems.add(std::make_unique<Probe>(recorder, "c", SystemPhase::Tick));
    (void)systems.run_frame();
    const std::vector<std::string> expected{"a", "b", "c"};
    REQUIRE(recorder.calls == expected);
    const std::vector<std::string_view> order = systems.order();
    REQUIRE(order.size() == 3u);
    REQUIRE(order[0] == "a");
    REQUIRE(order[2] == "c");
}

TEST_CASE(systems_refuse_empty_and_duplicate_names) {
    Recorder recorder;
    SystemCollection systems;
    REQUIRE(!systems.add(nullptr));
    REQUIRE(!systems.add(std::make_unique<Probe>(recorder, "", SystemPhase::Tick)));
    REQUIRE(systems.add(std::make_unique<Probe>(recorder, "step", SystemPhase::Tick)));
    // A duplicate would make a failure report ambiguous, and the report is how a failure is attributed.
    REQUIRE(!systems.add(std::make_unique<Probe>(recorder, "step", SystemPhase::Render)));
    REQUIRE(systems.size() == 1u);
    REQUIRE(systems.find("step") != nullptr);
    REQUIRE(systems.find("other") == nullptr);
}

TEST_CASE(systems_skip_without_dropping_and_report_failures_by_name) {
    Recorder recorder;
    SystemCollection systems;
    (void)systems.add(std::make_unique<Probe>(recorder, "off", SystemPhase::Tick, false, true));
    (void)systems.add(std::make_unique<Probe>(recorder, "bad", SystemPhase::Tick, true, false));
    (void)systems.add(std::make_unique<Probe>(recorder, "after", SystemPhase::Tick, true, true));

    const SystemRunReport report = systems.run_frame();
    REQUIRE(report.skipped == 1u);
    REQUIRE(report.ran == 2u);
    REQUIRE(report.failed == 1u);
    REQUIRE(!report.ok());
    REQUIRE(report.failures.size() == 1u);
    REQUIRE(report.failures[0] == "bad");
    // A failure never stops the phase: the step after it still ran.
    const std::vector<std::string> expected{"bad", "after"};
    REQUIRE(recorder.calls == expected);
}

TEST_CASE(systems_phase_names_are_stable) {
    REQUIRE(system_phase_name(SystemPhase::PrePhysics) == "pre-physics");
    REQUIRE(system_phase_name(SystemPhase::Tick) == "tick");
    REQUIRE(system_phase_name(SystemPhase::PostTick) == "post-tick");
    REQUIRE(system_phase_name(SystemPhase::Render) == "render");
    REQUIRE(kSystemPhaseCount == 4u);
}
