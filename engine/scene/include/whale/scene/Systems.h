#pragma once

// Phase-tagged systems (class-model migration, step 2b).
//
// The sample's frame is one long function today; this is the backbone that lets it become a set of systems
// with declared phases. A system is a name, a phase and one `run()`; the collection owns it, orders it and
// reports what it did. Nothing here knows about rendering, assets or the editor, which is what makes it the
// right layer to hang the rest on.
//
// Three rules, each of which exists because the alternative silently reorders work:
//  * **Phase order is fixed**: PrePhysics, Tick, PostTick, Render, Count. A system cannot choose to run later
//    than its phase, so "render" work can never be scheduled before "tick".
//  * **Within a phase, insertion order decides**, and the collection refuses to re-sort: a system that must run
//    before another says so by being registered earlier, which is visible at the registration site.
//  * **A failing system does not stop the frame.** `run()` catches its false return, records the failure next
//    to the system's name and keeps going, because stopping mid-phase leaves more invariants broken than a
//    skipped step.

#include "whale/core/Config.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace whale::scene {

enum class SystemPhase : u8 {
    PrePhysics = 0,
    Tick = 1,
    PostTick = 2,
    Render = 3,
};

inline constexpr u32 kSystemPhaseCount = 4;

[[nodiscard]] std::string_view system_phase_name(SystemPhase phase);

// One step of a frame. `should_run()` is the opt-in hook a feature flag uses, so a disabled system costs a
// branch instead of a registration change (registration order is meaningful, so it must not depend on flags).
class System {
public:
    explicit System(std::string name, SystemPhase phase) : name_(std::move(name)), phase_(phase) {}
    virtual ~System() = default;
    System(const System&) = delete;
    System& operator=(const System&) = delete;

    [[nodiscard]] std::string_view name() const { return name_; }
    [[nodiscard]] SystemPhase phase() const { return phase_; }
    [[nodiscard]] virtual bool should_run() const { return true; }
    // Returns false to report a failure. The collection records it and continues.
    [[nodiscard]] virtual bool run() = 0;

private:
    std::string name_;
    SystemPhase phase_;
};

struct SystemRunReport {
    u32 ran = 0;
    u32 skipped = 0;
    u32 failed = 0;
    // Names of the systems that returned false, in run order, so a log names the culprit.
    std::vector<std::string> failures;

    [[nodiscard]] bool ok() const { return failed == 0; }
};

class SystemCollection {
public:
    // Appends to its phase's list. Returns false for an empty name or a duplicate (a duplicate would make the
    // report ambiguous, and the report is how a failure is attributed).
    [[nodiscard]] bool add(std::unique_ptr<System> system);
    [[nodiscard]] std::size_t size() const { return systems_.size(); }
    [[nodiscard]] std::size_t size(SystemPhase phase) const;
    [[nodiscard]] bool empty() const { return systems_.empty(); }

    [[nodiscard]] System* find(std::string_view name);
    [[nodiscard]] const System* find(std::string_view name) const;
    // Registered names in run order: the report and a debug panel both read this.
    [[nodiscard]] std::vector<std::string_view> order() const;

    // Runs every system of one phase, in registration order. `report` accumulates across calls, so a caller can
    // run all four phases and present one summary.
    void run_phase(SystemPhase phase, SystemRunReport& report);
    // Runs all four phases in order.
    [[nodiscard]] SystemRunReport run_frame();

    void clear() { systems_.clear(); }

private:
    std::vector<std::unique_ptr<System>> systems_;
};

} // namespace whale::scene
