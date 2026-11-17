#pragma once

#include "whale/core/Log.h"
#include "whale/scene/Registry.h"

#include <functional>
#include <utility>
#include <vector>

namespace whale {

// Deferred structural mutations for one system/batch. Commands apply in
// submission order; a command targeting an entity that is no longer valid is
// dropped with a warning. `create` is immediate and main-thread only.
class CommandBuffer {
public:
    explicit CommandBuffer(Registry& registry) : registry_(registry) {}

    [[nodiscard]] Entity create() { return registry_.create(); }

    void destroy(Entity entity) {
        commands_.emplace_back([entity](Registry& registry) {
            if (!registry.valid(entity)) {
                WHALE_LOG_WARN("scene.commands", "dropping destroy for a stale entity {}", entity);
                return;
            }
            registry.destroy(entity);
        });
    }

    template<typename T, typename... Args> void add(Entity entity, Args&&... args) {
        commands_.emplace_back([entity, ... captured = std::forward<Args>(args)](Registry& registry) mutable {
            if (!registry.valid(entity)) {
                WHALE_LOG_WARN("scene.commands", "dropping add for a stale entity {}", entity);
                return;
            }
            registry.emplace<T>(entity, std::move(captured)...);
        });
    }

    template<typename T> void remove(Entity entity) {
        commands_.emplace_back([entity](Registry& registry) {
            if (!registry.valid(entity)) {
                WHALE_LOG_WARN("scene.commands", "dropping remove for a stale entity {}", entity);
                return;
            }
            registry.remove<T>(entity);
        });
    }

    void clear() { commands_.clear(); }

    [[nodiscard]] usize size() const noexcept { return commands_.size(); }

    // Applies the queued commands in order, then empties the buffer.
    void flush() {
        for (std::function<void(Registry&)>& command : commands_) {
            command(registry_);
        }
        commands_.clear();
    }

private:
    Registry& registry_;
    std::vector<std::function<void(Registry&)>> commands_;
};

} // namespace whale
