#include "whale/ecs/Phases.h"

#include <algorithm>

namespace whale::ecs {

PhaseCoordinator::Phase* PhaseCoordinator::find(PhaseId phase) {
    const auto it = std::find_if(phases_.begin(), phases_.end(),
                                 [phase](const Phase& entry) { return entry.id == phase; });
    return it == phases_.end() ? nullptr : &*it;
}

const PhaseCoordinator::Phase* PhaseCoordinator::find(PhaseId phase) const {
    const auto it = std::find_if(phases_.begin(), phases_.end(),
                                 [phase](const Phase& entry) { return entry.id == phase; });
    return it == phases_.end() ? nullptr : &*it;
}

PhaseCoordinator::PhaseId PhaseCoordinator::register_phase(const std::string& name) {
    const PhaseId existing = find_phase(name);
    if (existing != kInvalidPhase) {
        return existing;
    }
    Phase phase;
    phase.id = next_phase_id_++;
    phase.name = name;
    phases_.push_back(std::move(phase));
    return phases_.back().id;
}

void PhaseCoordinator::unregister_phase(PhaseId phase) {
    const auto it = std::find_if(phases_.begin(), phases_.end(),
                                 [phase](const Phase& entry) { return entry.id == phase; });
    if (it != phases_.end()) {
        phases_.erase(it);
    }
}

PhaseCoordinator::PhaseId PhaseCoordinator::find_phase(const std::string& name) const {
    const auto it = std::find_if(phases_.begin(), phases_.end(),
                                 [&name](const Phase& entry) { return entry.name == name; });
    return it == phases_.end() ? kInvalidPhase : it->id;
}

std::uint64_t PhaseCoordinator::add_processor(PhaseId phase, PhaseCallback callback) {
    Phase* target = find(phase);
    if (target == nullptr) {
        return 0;
    }
    const std::uint64_t id = next_processor_id_++;
    target->processors.push_back(Phase::Processor{id, std::move(callback)});
    return id;
}

void PhaseCoordinator::remove_processor(PhaseId phase, std::uint64_t processor_id) {
    Phase* target = find(phase);
    if (target == nullptr) {
        return;
    }
    const auto it = std::find_if(target->processors.begin(), target->processors.end(),
                                 [processor_id](const Phase::Processor& processor) {
                                     return processor.id == processor_id;
                                 });
    if (it != target->processors.end()) {
        target->processors.erase(it);
    }
}

u32 PhaseCoordinator::trigger(PhaseId phase, EntityManager& manager) {
    Phase* target = find(phase);
    if (target == nullptr) {
        return 0;
    }
    ++target->triggers;
    // Snapshot the list: a processor may register or remove processors.
    const std::vector<Phase::Processor> processors = target->processors;
    for (const Phase::Processor& processor : processors) {
        processor.callback(manager);
    }
    return static_cast<u32>(processors.size());
}

u32 PhaseCoordinator::processor_count(PhaseId phase) const {
    const Phase* target = find(phase);
    return target == nullptr ? 0 : static_cast<u32>(target->processors.size());
}

u32 PhaseCoordinator::trigger_count(PhaseId phase) const {
    const Phase* target = find(phase);
    return target == nullptr ? 0 : target->triggers;
}

} // namespace whale::ecs
