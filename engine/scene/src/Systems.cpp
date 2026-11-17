#include "whale/scene/Systems.h"

namespace whale::scene {

std::string_view system_phase_name(SystemPhase phase) {
    switch (phase) {
    case SystemPhase::PrePhysics:
        return "pre-physics";
    case SystemPhase::Tick:
        return "tick";
    case SystemPhase::PostTick:
        return "post-tick";
    case SystemPhase::Render:
        return "render";
    }
    return "unknown";
}

bool SystemCollection::add(std::unique_ptr<System> system) {
    if (system == nullptr || system->name().empty()) {
        return false;
    }
    if (find(system->name()) != nullptr) {
        return false;
    }
    systems_.push_back(std::move(system));
    return true;
}

std::size_t SystemCollection::size(SystemPhase phase) const {
    std::size_t total = 0;
    for (const auto& system : systems_) {
        if (system->phase() == phase) {
            ++total;
        }
    }
    return total;
}

System* SystemCollection::find(std::string_view name) {
    for (const auto& system : systems_) {
        if (system->name() == name) {
            return system.get();
        }
    }
    return nullptr;
}

const System* SystemCollection::find(std::string_view name) const {
    for (const auto& system : systems_) {
        if (system->name() == name) {
            return system.get();
        }
    }
    return nullptr;
}

std::vector<std::string_view> SystemCollection::order() const {
    std::vector<std::string_view> names;
    names.reserve(systems_.size());
    for (const auto& system : systems_) {
        names.push_back(system->name());
    }
    return names;
}

void SystemCollection::run_phase(SystemPhase phase, SystemRunReport& report) {
    for (const auto& system : systems_) {
        if (system->phase() != phase) {
            continue;
        }
        if (!system->should_run()) {
            ++report.skipped;
            continue;
        }
        ++report.ran;
        if (!system->run()) {
            ++report.failed;
            // The name, not an index: a failure has to be attributable from a log line alone.
            report.failures.emplace_back(system->name());
        }
        // A failure never stops the phase: skipping the rest leaves more invariants broken than a bad step.
    }
}

SystemRunReport SystemCollection::run_frame() {
    SystemRunReport report;
    for (u32 index = 0; index < kSystemPhaseCount; ++index) {
        run_phase(static_cast<SystemPhase>(index), report);
    }
    return report;
}

} // namespace whale::scene
