#include "whale/ai/BehaviorTree.h"

#include <cmath>
#include <utility>
#include <vector>

namespace whale::ai {

namespace {

[[nodiscard]] bool is_numeric(BlackboardKeyType type) noexcept {
    return type == BlackboardKeyType::Int || type == BlackboardKeyType::Float;
}

[[nodiscard]] bool is_ordered_compare(CompareOp op) noexcept {
    return op == CompareOp::Less || op == CompareOp::LessEqual || op == CompareOp::Greater ||
           op == CompareOp::GreaterEqual;
}

[[nodiscard]] bool same_type_or_unused(const BlackboardValue& value, BlackboardKeyType type) noexcept {
    // Type defaults are still tagged, so every value carries a type.
    return value.type == type;
}

} // namespace

const BtNode& BehaviorTree::node(NodeId id) const {
    WHALE_ASSERT(id < nodes_.size(), "behavior tree node id out of range");
    return nodes_[id];
}

std::expected<void, TreeValidationError> BehaviorTree::validate() const {
    if (nodes_.empty()) {
        return std::unexpected(TreeValidationError{"tree has no nodes", kInvalidNodeId});
    }
    if (nodes_.size() > kMaxTreeNodes) {
        return std::unexpected(TreeValidationError{"tree exceeds the node limit", kInvalidNodeId});
    }
    if (root_ == kInvalidNodeId) {
        return std::unexpected(TreeValidationError{"tree has no root", kInvalidNodeId});
    }
    if (root_ >= nodes_.size()) {
        return std::unexpected(TreeValidationError{"root id is out of range", root_});
    }
    // The binary format caps the key table at kMaxTreeNodes (see
    // BehaviorTreeSerialization.cpp), and the builder has no cap of its own, so a
    // definition with more keys than that validated cleanly and then failed to load
    // back: a valid tree whose asset silently could not be read. Enforce the format's
    // limit here, where it costs an authoring error instead of a broken asset.
    if (blackboard_.size() > kMaxTreeNodes) {
        return std::unexpected(
            TreeValidationError{"blackboard exceeds the key limit", kInvalidNodeId});
    }

    const usize node_count = nodes_.size();
    std::vector<u8> state(node_count, 0); // 0 = unvisited, 1 = on stack, 2 = done
    std::vector<bool> reachable(node_count, false);
    std::vector<bool> service_used(node_count, false);

    // Iterative DFS with an explicit depth cap keeps validation safe even for
    // hand-built trees that are deeper than the runtime allows.
    struct Frame {
        NodeId id;
        u32 depth;
        usize next_child;
        bool entered;
    };

    std::vector<Frame> stack;
    stack.push_back(Frame{root_, 0, 0, false});

    while (!stack.empty()) {
        Frame& frame = stack.back();
        const NodeId id = frame.id;
        if (id >= nodes_.size()) {
            return std::unexpected(TreeValidationError{"child id is out of range", id});
        }
        if (!frame.entered) {
            if (frame.depth > kMaxTreeDepth) {
                return std::unexpected(TreeValidationError{"tree exceeds the depth limit", id});
            }
            if (state[id] == 1) {
                return std::unexpected(TreeValidationError{"tree contains a cycle", id});
            }
            if (state[id] == 2) {
                return std::unexpected(TreeValidationError{"node is reached more than once", id});
            }

            const BtNode& current = nodes_[id];
            if (current.type == NodeType::Service) {
                return std::unexpected(
                    TreeValidationError{"service node used as an execution child", id});
            }

            state[id] = 1;
            reachable[id] = true;
            frame.entered = true;

            if (current.type == NodeType::Composite) {
                if (current.children.empty()) {
                    return std::unexpected(
                        TreeValidationError{"composite has no children", id});
                }
            } else if (current.type == NodeType::Decorator) {
                if (current.children.size() != 1) {
                    return std::unexpected(
                        TreeValidationError{"decorator must have exactly one child", id});
                }
            } else if (current.type == NodeType::Task) {
                if (!current.children.empty()) {
                    return std::unexpected(
                        TreeValidationError{"task must not have children", id});
                }
            }

            // Duplicate children would make activation order ambiguous.
            for (usize left = 0; left < current.children.size(); ++left) {
                for (usize right = left + 1; right < current.children.size(); ++right) {
                    if (current.children[left] == current.children[right]) {
                        return std::unexpected(
                            TreeValidationError{"node lists the same child twice", id});
                    }
                }
            }

            // Services are auxiliary: validate them here and mark them
            // reachable, but never push them on the execution stack.
            for (NodeId service_id : current.services) {
                if (service_id >= nodes_.size()) {
                    return std::unexpected(
                        TreeValidationError{"service id is out of range", service_id});
                }
                if (nodes_[service_id].type != NodeType::Service) {
                    return std::unexpected(
                        TreeValidationError{"attached node is not a service", service_id});
                }
                if (!nodes_[service_id].children.empty()) {
                    return std::unexpected(
                        TreeValidationError{"service must not have children", service_id});
                }
                if (service_used[service_id]) {
                    return std::unexpected(
                        TreeValidationError{"service is attached to more than one node", service_id});
                }
                service_used[service_id] = true;
                reachable[service_id] = true;
            }
        }

        const BtNode& current = nodes_[id];
        if (frame.next_child < current.children.size()) {
            const NodeId child = current.children[frame.next_child++];
            stack.push_back(Frame{child, frame.depth + 1, 0, false});
            continue;
        }

        state[id] = 2;
        stack.pop_back();
    }

    for (usize index = 0; index < node_count; ++index) {
        if (!reachable[index]) {
            return std::unexpected(
                TreeValidationError{"orphan node is not reachable from the root", static_cast<NodeId>(index)});
        }
    }

    // Blackboard references and numeric sanity. This runs after the structural
    // walk so a malformed node id cannot index the table.
    for (usize index = 0; index < node_count; ++index) {
        const NodeId id = static_cast<NodeId>(index);
        const BtNode& current = nodes_[id];
        switch (current.type) {
        case NodeType::Task: {
            if (current.task.type == TaskType::MoveTo) {
                if (current.task.target_from_key) {
                    const BlackboardKey* key = blackboard_.find(current.task.target_key);
                    if (key == nullptr) {
                        return std::unexpected(
                            TreeValidationError{"MoveTo target key does not exist", id});
                    }
                    if (key->type != BlackboardKeyType::Vec3) {
                        return std::unexpected(
                            TreeValidationError{"MoveTo target key must be a Vec3 key", id});
                    }
                }
                if (!current.task.target_from_key &&
                    !(std::isfinite(current.task.target.x) &&
                      std::isfinite(current.task.target.y) &&
                      std::isfinite(current.task.target.z))) {
                    return std::unexpected(
                        TreeValidationError{"MoveTo target must be finite", id});
                }
                // Non-finite tunables have to be rejected explicitly: every check below is
                // an ordered comparison, and every ordered comparison against NaN is false,
                // so NaN used to pass validation and then stall the task forever (NaN
                // tolerance never satisfies the arrival test, NaN speed goes straight into
                // the navigation bridge).
                if (!std::isfinite(current.task.tolerance)) {
                    return std::unexpected(
                        TreeValidationError{"MoveTo tolerance must be finite", id});
                }
                if (!std::isfinite(current.task.move_speed)) {
                    return std::unexpected(
                        TreeValidationError{"MoveTo speed must be finite", id});
                }
                if (current.task.tolerance < 0.0f) {
                    return std::unexpected(
                        TreeValidationError{"MoveTo tolerance must not be negative", id});
                }
                if (current.task.move_speed <= 0.0f) {
                    return std::unexpected(
                        TreeValidationError{"MoveTo speed must be positive", id});
                }
            } else if (current.task.type == TaskType::Wait) {
                if (!std::isfinite(current.task.duration)) {
                    return std::unexpected(
                        TreeValidationError{"Wait duration must be finite", id});
                }
                if (current.task.duration < 0.0f) {
                    return std::unexpected(
                        TreeValidationError{"Wait duration must not be negative", id});
                }
            } else if (current.task.type == TaskType::PlayAnimation) {
                if (current.task.animation.empty()) {
                    return std::unexpected(
                        TreeValidationError{"PlayAnimation needs an animation name", id});
                }
                if (!std::isfinite(current.task.duration)) {
                    return std::unexpected(
                        TreeValidationError{"PlayAnimation duration must be finite", id});
                }
                if (current.task.duration < 0.0f) {
                    return std::unexpected(
                        TreeValidationError{"PlayAnimation duration must not be negative", id});
                }
            } else if (current.task.type == TaskType::SetBlackboard) {
                const BlackboardKey* key = blackboard_.find(current.task.key);
                if (key == nullptr) {
                    return std::unexpected(
                        TreeValidationError{"SetBlackboard key does not exist", id});
                }
                if (!same_type_or_unused(current.task.value, key->type)) {
                    return std::unexpected(
                        TreeValidationError{"SetBlackboard value type does not match the key", id});
                }
            }
            break;
        }
        case NodeType::Decorator: {
            if (current.decorator.type == DecoratorType::Condition) {
                const ConditionSpec& condition = current.decorator.condition;
                const BlackboardKey* key = blackboard_.find(condition.key);
                if (key == nullptr) {
                    return std::unexpected(
                        TreeValidationError{"condition key does not exist", id});
                }
                if (condition.op != CompareOp::IsSet && condition.op != CompareOp::IsNotSet) {
                    if (!same_type_or_unused(condition.value, key->type)) {
                        return std::unexpected(
                            TreeValidationError{"condition value type does not match the key", id});
                    }
                    if (is_ordered_compare(condition.op) && !is_numeric(key->type)) {
                        return std::unexpected(TreeValidationError{
                            "ordered comparison needs an int or float key", id});
                    }
                }
            } else if (current.decorator.type == DecoratorType::Cooldown) {
                if (!std::isfinite(current.decorator.cooldown)) {
                    return std::unexpected(
                        TreeValidationError{"cooldown must be finite", id});
                }
                if (current.decorator.cooldown < 0.0f) {
                    return std::unexpected(
                        TreeValidationError{"cooldown must not be negative", id});
                }
            }
            break;
        }
        case NodeType::Service: {
            if (current.service.type == ServiceType::SetBlackboard) {
                const BlackboardKey* key = blackboard_.find(current.service.key);
                if (key == nullptr) {
                    return std::unexpected(
                        TreeValidationError{"service key does not exist", id});
                }
                if (!same_type_or_unused(current.service.value, key->type)) {
                    return std::unexpected(
                        TreeValidationError{"service value type does not match the key", id});
                }
                if (!std::isfinite(current.service.interval)) {
                    return std::unexpected(
                        TreeValidationError{"service interval must be finite", id});
                }
                if (current.service.interval <= 0.0f) {
                    return std::unexpected(
                        TreeValidationError{"service interval must be positive", id});
                }
            }
            break;
        }
        case NodeType::Composite:
            break;
        }
    }

    return {};
}

NodeId TreeBuilder::add_composite(CompositeType type, std::string name) {
    BtNode node;
    node.type = NodeType::Composite;
    node.composite = type;
    node.name = std::move(name);
    return add_node(std::move(node));
}

NodeId TreeBuilder::add_parallel(ParallelPolicy policy, std::string name) {
    BtNode node;
    node.type = NodeType::Composite;
    node.composite = CompositeType::Parallel;
    node.parallel = policy;
    node.name = std::move(name);
    return add_node(std::move(node));
}

NodeId TreeBuilder::add_task(TaskSpec spec, std::string name) {
    BtNode node;
    node.type = NodeType::Task;
    node.task = std::move(spec);
    node.name = std::move(name);
    return add_node(std::move(node));
}

NodeId TreeBuilder::add_decorator(DecoratorSpec spec, std::string name) {
    BtNode node;
    node.type = NodeType::Decorator;
    node.decorator = std::move(spec);
    node.name = std::move(name);
    return add_node(std::move(node));
}

NodeId TreeBuilder::add_service(ServiceSpec spec, std::string name) {
    BtNode node;
    node.type = NodeType::Service;
    node.service = std::move(spec);
    node.name = std::move(name);
    return add_node(std::move(node));
}

NodeId TreeBuilder::add_node(BtNode node) {
    const NodeId id = static_cast<NodeId>(tree_.nodes_.size());
    WHALE_ASSERT(tree_.nodes_.size() < kMaxTreeNodes, "behavior tree node limit exceeded");
    tree_.nodes_.push_back(std::move(node));
    return id;
}

void TreeBuilder::add_child(NodeId parent, NodeId child) {
    WHALE_ASSERT(parent < tree_.nodes_.size(), "add_child parent id out of range");
    WHALE_ASSERT(child < tree_.nodes_.size(), "add_child child id out of range");
    tree_.nodes_[parent].children.push_back(child);
}

void TreeBuilder::attach_service(NodeId host, NodeId service) {
    WHALE_ASSERT(host < tree_.nodes_.size(), "attach_service host id out of range");
    WHALE_ASSERT(service < tree_.nodes_.size(), "attach_service service id out of range");
    tree_.nodes_[host].services.push_back(service);
}

void TreeBuilder::add_blackboard_key(std::string name, BlackboardKeyType type) {
    WHALE_ASSERT(tree_.blackboard_.size() <= kMaxTreeNodes, "blackboard key limit exceeded");
    tree_.blackboard_.add(std::move(name), type);
}

void TreeBuilder::add_blackboard_key(std::string name, BlackboardKeyType type,
                                     BlackboardValue default_value) {
    WHALE_ASSERT(tree_.blackboard_.size() <= kMaxTreeNodes, "blackboard key limit exceeded");
    tree_.blackboard_.add(std::move(name), type, std::move(default_value));
}

std::expected<BehaviorTree, TreeValidationError> TreeBuilder::build() && {
    if (auto validation = tree_.validate(); !validation) {
        return std::unexpected(std::move(validation.error()));
    }
    return std::move(tree_);
}

} // namespace whale::ai
