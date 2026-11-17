#pragma once

// ECS processing phases: named, independently triggerable units of processor
// execution. When a phase runs is the driver's business (spec invariant P2):
// this coordinator only owns registration order and the per-phase trigger.

#include "whale/ecs/Ecs.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace whale::ecs {

using PhaseCallback = std::function<void(EntityManager&)>;

class PhaseCoordinator {
public:
    using PhaseId = std::uint64_t;
    inline static constexpr PhaseId kInvalidPhase = 0;

    // Registers a phase (or returns the existing id for the same name).
    [[nodiscard]] PhaseId register_phase(const std::string& name);
    void unregister_phase(PhaseId id);

    // Registers a processor on a phase; processors run in registration order
    // when the phase is triggered.
    [[nodiscard]] std::uint64_t add_processor(PhaseId phase, PhaseCallback callback);
    void remove_processor(PhaseId phase, std::uint64_t processor_id);

    // Triggers one phase. Returns the number of processors that ran.
    u32 trigger(PhaseId phase, EntityManager& manager);

    [[nodiscard]] u32 phase_count() const { return static_cast<u32>(phases_.size()); }
    [[nodiscard]] u32 processor_count(PhaseId phase) const;
    [[nodiscard]] u32 trigger_count(PhaseId phase) const;
    [[nodiscard]] bool has_phase(PhaseId phase) const { return find(phase) != nullptr; }
    [[nodiscard]] PhaseId find_phase(const std::string& name) const;

private:
    struct Phase {
        PhaseId id = kInvalidPhase;
        std::string name;
        u32 triggers = 0;
        struct Processor {
            std::uint64_t id = 0;
            PhaseCallback callback;
        };
        std::vector<Processor> processors;
    };

    [[nodiscard]] Phase* find(PhaseId phase);
    [[nodiscard]] const Phase* find(PhaseId phase) const;

    std::vector<Phase> phases_;
    PhaseId next_phase_id_ = 1;
    std::uint64_t next_processor_id_ = 1;
};

} // namespace whale::ecs
