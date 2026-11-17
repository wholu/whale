#pragma once

#include "whale/ai/BehaviorTree.h"
#include "whale/ai/BehaviorTreeRuntime.h"
#include "whale/ai/Blackboard.h"
#include "whale/core/Config.h"

#include <memory>
#include <string>
#include <utility>

namespace whale {

// Per-entity behavior tree instance. `tree` is shared between all agents that
// run the same asset; the runtime and blackboard are per-agent state.
//
// Only `tree_asset_id` and `enabled` are serialized. Runtime state is rebuilt
// when a tree is bound after loading; a game resolves the asset id through its
// asset registry and calls set_tree().
struct BehaviorTreeComponent {
    u64 tree_asset_id = 0;
    bool enabled = true;

    // Runtime.
    std::shared_ptr<const ai::BehaviorTree> tree;
    ai::Blackboard blackboard;
    ai::BehaviorTreeRuntime runtime;
    ai::Status last_status = ai::Status::Idle;
    std::string requested_animation;
    u64 tick_count = 0;

    [[nodiscard]] bool has_tree() const noexcept { return tree != nullptr; }

    void set_tree(std::shared_ptr<const ai::BehaviorTree> value) {
        tree = std::move(value);
        blackboard.attach(tree != nullptr ? &tree->blackboard() : nullptr);
        runtime.set_tree(tree.get());
        last_status = ai::Status::Idle;
        requested_animation.clear();
        tick_count = 0;
    }
};

} // namespace whale
