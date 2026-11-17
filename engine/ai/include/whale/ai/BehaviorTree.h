#pragma once

#include "whale/ai/Blackboard.h"
#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/math/Vec.h"

#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace whale::ai {

inline constexpr u32 kInvalidNodeId = 0xFFFFFFFFu;
inline constexpr u32 kMaxTreeNodes = 4096;
inline constexpr u32 kMaxTreeDepth = 128;
using NodeId = u32;

enum class NodeType : u8 {
    Composite = 0,
    Task = 1,
    Decorator = 2,
    Service = 3,
};

enum class CompositeType : u8 {
    Sequence = 0,
    Selector = 1,
    Parallel = 2,
};

// Parallel runs every child each tick. RequireAll succeeds when all children
// succeed and fails on the first failure. RequireOne succeeds on the first
// success and aborts the remaining running children.
enum class ParallelPolicy : u8 {
    RequireAll = 0,
    RequireOne = 1,
};

enum class TaskType : u8 {
    MoveTo = 0,
    Wait = 1,
    PlayAnimation = 2,
    SetBlackboard = 3,
};

enum class DecoratorType : u8 {
    Condition = 0,
    Cooldown = 1,
    Inverter = 2,
    Loop = 3,
};

enum class ServiceType : u8 {
    SetBlackboard = 0,
};

enum class CompareOp : u8 {
    Equal = 0,
    NotEqual = 1,
    Less = 2,
    LessEqual = 3,
    Greater = 4,
    GreaterEqual = 5,
    IsSet = 6,
    IsNotSet = 7,
};

struct ConditionSpec {
    std::string key;
    CompareOp op = CompareOp::IsSet;
    BlackboardValue value{};
};

struct TaskSpec {
    TaskType type = TaskType::Wait;

    // MoveTo. When `target_from_key` is true the key must be a Vec3 key; the
    // literal `target` is ignored.
    Vec3 target{};
    bool target_from_key = false;
    std::string target_key;
    f32 tolerance = 0.2f;
    f32 move_speed = 3.0f;

    // Wait and the minimum hold time after PlayAnimation.
    f32 duration = 0.0f;

    // PlayAnimation.
    std::string animation;

    // SetBlackboard.
    std::string key;
    BlackboardValue value{};
};

struct DecoratorSpec {
    DecoratorType type = DecoratorType::Condition;
    ConditionSpec condition{};

    // Cooldown, in seconds, measured on the runtime's simulation clock.
    f32 cooldown = 1.0f;

    // Loop count. Zero means infinite; the step budget bounds it.
    u32 loops = 1;

    // Condition decorators re-evaluate every tick while the child runs. When
    // true, a failing condition aborts the running child immediately.
    bool abort_on_condition_failure = true;
};

struct ServiceSpec {
    ServiceType type = ServiceType::SetBlackboard;
    std::string key;
    BlackboardValue value{};
    f32 interval = 0.5f;
};

// One node in the authored tree. A node is one of four kinds; irrelevant
// fields stay at their defaults. Service nodes are referenced from a host
// node's `services` list and are never children.
struct BtNode {
    NodeType type = NodeType::Task;
    std::string name;
    Array<NodeId> children;
    Array<NodeId> services;

    CompositeType composite = CompositeType::Sequence;
    ParallelPolicy parallel = ParallelPolicy::RequireAll;

    TaskSpec task{};
    DecoratorSpec decorator{};
    ServiceSpec service{};
};

struct TreeValidationError {
    std::string message;
    NodeId node = kInvalidNodeId;
};

// Immutable authored tree. Node ids are indices into `nodes()`, so the tree
// must be rebuilt (not patched) after editing. Instances are cheap to share
// between agents through std::shared_ptr.
class BehaviorTree {
public:
    BehaviorTree() = default;

    [[nodiscard]] bool valid() const noexcept {
        // The root must be a real node index: the runtime indexes node memory
        // and the node table with it. `!nodes_.empty()` alone is not enough.
        return root_ != kInvalidNodeId && root_ < nodes_.size();
    }
    [[nodiscard]] NodeId root() const noexcept { return root_; }
    [[nodiscard]] u32 node_count() const noexcept { return static_cast<u32>(nodes_.size()); }
    [[nodiscard]] const BtNode& node(NodeId id) const;
    [[nodiscard]] bool has_node(NodeId id) const noexcept { return id < nodes_.size(); }
    [[nodiscard]] const Array<BtNode>& nodes() const noexcept { return nodes_; }
    [[nodiscard]] const BlackboardDefinition& blackboard() const noexcept { return blackboard_; }

    // Structural validation: valid root and child ids, no cycles, no orphan
    // nodes, no depth overflow, service/child arity, and blackboard references.
    // The key table is capped at kMaxTreeNodes too, because the binary format caps it:
    // without this a definition with more keys validated cleanly and then failed to
    // deserialize, leaving an asset that could never be loaded back.
    // Tunables must also be finite: every range check is an ordered comparison, so
    // NaN would silently pass (a NaN Wait never completes, a NaN service interval
    // never fires, a NaN MoveTo target reaches the navigation bridge).
    [[nodiscard]] std::expected<void, TreeValidationError> validate() const;

    // Deterministic little-endian format, version 1. Round-trips the complete
    // authored tree including the blackboard definition.
    [[nodiscard]] Array<u8> serialize() const;
    [[nodiscard]] static std::expected<BehaviorTree, TreeValidationError>
    deserialize(std::span<const u8> bytes);

private:
    friend class TreeBuilder;
    friend class BehaviorTreeSerialization;

    Array<BtNode> nodes_;
    NodeId root_ = kInvalidNodeId;
    BlackboardDefinition blackboard_;
};

// Authoring helper. Adding nodes does not validate; call build() to obtain a
// validated BehaviorTree or an error describing the first problem.
class TreeBuilder {
public:
    TreeBuilder() = default;

    NodeId add_composite(CompositeType type, std::string name = {});
    NodeId add_parallel(ParallelPolicy policy, std::string name = {});
    NodeId add_task(TaskSpec spec, std::string name = {});
    NodeId add_decorator(DecoratorSpec spec, std::string name = {});
    NodeId add_service(ServiceSpec spec, std::string name = {});

    // Internal hook for the deserializer; also usable by tools that already
    // hold a fully formed node.
    NodeId add_node(BtNode node);

    void add_child(NodeId parent, NodeId child);
    void attach_service(NodeId host, NodeId service);
    void set_root(NodeId root) noexcept { tree_.root_ = root; }

    void add_blackboard_key(std::string name, BlackboardKeyType type);
    void add_blackboard_key(std::string name, BlackboardKeyType type, BlackboardValue default_value);

    [[nodiscard]] std::expected<BehaviorTree, TreeValidationError> build() &&;

    // Escape hatch for tests and tools that need to exercise the runtime's
    // behavior on an unvalidated tree. The result may be structurally invalid;
    // callers must treat `BehaviorTree::valid() == false` as "do not tick".
    [[nodiscard]] BehaviorTree build_unchecked() && noexcept { return std::move(tree_); }

private:
    BehaviorTree tree_;
};

} // namespace whale::ai
