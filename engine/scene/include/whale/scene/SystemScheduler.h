#pragma once

#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/scene/ComponentTypeId.h"

#include <array>
#include <functional>
#include <string>
#include <string_view>

namespace whale {

class Scene;
class CommandBuffer;

enum class SystemStage : u8 {
    FrameStart = 0,
    PrePhysics,
    DuringPhysics,
    PostPhysics,
    FrameEnd,
};

inline constexpr usize kSystemStageCount = 5;

[[nodiscard]] constexpr usize stage_index(SystemStage stage) noexcept {
    return static_cast<usize>(stage);
}

[[nodiscard]] constexpr const char* stage_name(SystemStage stage) noexcept {
    switch (stage) {
    case SystemStage::FrameStart:
        return "FrameStart";
    case SystemStage::PrePhysics:
        return "PrePhysics";
    case SystemStage::DuringPhysics:
        return "DuringPhysics";
    case SystemStage::PostPhysics:
        return "PostPhysics";
    case SystemStage::FrameEnd:
        return "FrameEnd";
    }
    return "Unknown";
}

// Declared component access. Two systems conflict when their writes overlap,
// or when one writes what the other reads. A system that declares nothing is
// exclusive and conflicts with everything.
struct SystemAccess {
    Array<ComponentTypeId> reads;
    Array<ComponentTypeId> writes;
    bool exclusive = false;

    template<typename... Ts> SystemAccess& read() {
        (reads.push_back(type_id<Ts>()), ...);
        return *this;
    }

    template<typename... Ts> SystemAccess& write() {
        (writes.push_back(type_id<Ts>()), ...);
        return *this;
    }

    [[nodiscard]] bool is_exclusive() const noexcept {
        return exclusive || (reads.empty() && writes.empty());
    }

    [[nodiscard]] bool conflicts_with(const SystemAccess& other) const noexcept {
        if (is_exclusive() || other.is_exclusive()) {
            return true;
        }
        for (ComponentTypeId write : writes) {
            for (ComponentTypeId other_write : other.writes) {
                if (write == other_write) {
                    return true;
                }
            }
            for (ComponentTypeId other_read : other.reads) {
                if (write == other_read) {
                    return true;
                }
            }
        }
        for (ComponentTypeId write : other.writes) {
            for (ComponentTypeId read : reads) {
                if (write == read) {
                    return true;
                }
            }
        }
        return false;
    }
};

struct SystemContext {
    Scene& scene;
    CommandBuffer& commands;
};

struct SystemDesc {
    std::string name;
    SystemStage stage = SystemStage::FrameStart;
    SystemAccess access;
    Array<std::string> after;
    Array<std::string> before;
    std::function<void(SystemContext&)> run;
    std::function<bool()> has_work;
};

// Deterministic stage/batch scheduler.
//
// Within a stage: explicit after/before edges plus conflict edges (earlier
// registration first) produce a stable topological order. Batches are built
// greedily from the precedence depth. M8 runs batches sequentially and flushes
// each batch's CommandBuffer after it; the layout is ready for a job system.
class SystemScheduler {
public:
    u32 add_system(SystemDesc desc);
    void clear();

    void build();
    void run(Scene& scene);

    [[nodiscard]] usize system_count() const noexcept { return systems_.size(); }
    [[nodiscard]] const SystemDesc& system(u32 index) const { return systems_[index]; }

    [[nodiscard]] usize batch_count(SystemStage stage) const { return batches_[stage_index(stage)].size(); }
    [[nodiscard]] const Array<u32>& batch_systems(SystemStage stage, usize batch) const {
        return batches_[stage_index(stage)][batch];
    }

private:
    [[nodiscard]] u32 find_system(std::string_view name) const;

    Array<SystemDesc> systems_;
    std::array<Array<Array<u32>>, kSystemStageCount> batches_;
    bool built_ = false;
};

} // namespace whale
