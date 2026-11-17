#pragma once

#include "whale/ai/BehaviorTree.h"
#include "whale/core/Array.h"
#include "whale/core/Config.h"
#include "whale/math/Vec.h"
#include "whale/navigation/NavMesh.h"

#include <functional>
#include <string_view>

namespace whale::ai {

enum class Status : u8 {
    Idle = 0,
    Running = 1,
    Success = 2,
    Failure = 3,
    Aborted = 4,
};

[[nodiscard]] const char* status_name(Status status) noexcept;

// Everything a tree needs to observe and act on one agent. The runtime never
// touches the ECS: the integration layer fills the callbacks. A null callback
// means the action is unavailable and the related task fails cleanly.
struct AgentContext {
    u64 entity = 0;
    Vec3 position{};
    Vec3 forward{0.0f, 0.0f, -1.0f};

    Blackboard* blackboard = nullptr;
    const navigation::NavMesh* navmesh = nullptr;

    // Requested by MoveTo on activation. The scene bridge writes a
    // NavAgentComponent target; a test can record the request instead.
    std::function<void(u64 entity, const Vec3& target, f32 speed)> request_move;
    std::function<void(u64 entity)> cancel_move;

    // Requested by PlayAnimation on activation.
    std::function<void(u64 entity, std::string_view animation)> play_animation;

    // EQS/visibility hook. Returns true when the segment is unobstructed.
    // Reserved: no built-in task or condition reads this yet (EQS keeps its own
    // callback on its own query context), so wiring it up from the scene bridge
    // has no effect until a visibility node is added.
    std::function<bool(const Vec3& from, const Vec3& to)> visible;
};

struct RuntimeConfig {
    // Hard bound on node visits per tick. Loops, parallel fan-out, and
    // re-evaluation all consume steps, so a malformed or infinite tree fails
    // deterministically instead of hanging the simulation.
    //
    // The effective limit is `max(node_count + 1, max_steps_per_tick)`: one full
    // pass over the tree always fits, so a valid tree can never be truncated by
    // a budget smaller than itself. Lower this only to catch runaway loops.
    u32 max_steps_per_tick = 512;
    u32 max_depth = kMaxTreeDepth;
    bool log_budget_exhaustion = true;
};

// Snapshot of the last tick. Intended for debug UI and tests; it is rebuilt per
// tick and never points into the tree.
struct DebugSnapshot {
    Array<NodeId> active_path;
    Array<Status> statuses;
    u64 tick = 0;
    u32 steps_last_tick = 0;
    bool budget_exhausted = false;
    Status root_status = Status::Idle;
    u64 service_ticks = 0;
};

// Per-agent executor. It owns node memory for exactly one agent instance and
// borrows the tree and blackboard. Not thread-safe.
class BehaviorTreeRuntime {
public:
    BehaviorTreeRuntime() = default;
    explicit BehaviorTreeRuntime(const BehaviorTree* tree, RuntimeConfig config = {});

    void set_tree(const BehaviorTree* tree);
    void set_config(RuntimeConfig config) noexcept { config_ = config; }
    [[nodiscard]] const RuntimeConfig& config() const noexcept { return config_; }

    [[nodiscard]] const BehaviorTree* tree() const noexcept { return tree_; }
    [[nodiscard]] bool ready() const noexcept { return tree_ != nullptr && tree_->valid(); }

    // Clears all node memory and the simulation clock. The tree link remains.
    void reset();

    // Advances one fixed simulation step. Returns the root status. A terminal
    // root is reset and re-evaluated on the following tick.
    Status tick(const AgentContext& context, f32 fixed_dt);

    // Aborts a running tree. Task callbacks receive their cancel notification.
    void abort(const AgentContext& context);

    [[nodiscard]] Status root_status() const;
    [[nodiscard]] Status node_status(NodeId id) const;
    [[nodiscard]] u64 tick_count() const noexcept { return tick_count_; }
    [[nodiscard]] f64 time() const noexcept { return time_; }
    [[nodiscard]] const DebugSnapshot& debug_snapshot() const noexcept { return debug_; }

private:
    struct NodeMemory {
        Status status = Status::Idle;
        u32 cursor = 0;
        u32 counter = 0;
        f32 timer = 0.0f;
        f64 last_used = -1.0e9;
        f64 service_accumulator = 0.0;
        u32 service_ticks = 0;
        // Tick stamp of the last visit that advanced `service_accumulator`. A host can be
        // visited several times inside one tick (Loop re-runs its body, a Selector
        // re-evaluates earlier children), but a service advances on the simulation clock,
        // not on visits.
        u64 service_visit_tick = ~0ull;
        Vec3 target{};
        bool target_valid = false;
    };

    Status execute(NodeId id, const AgentContext& context, f32 fixed_dt, u32 depth);
    Status execute_composite(NodeId id, const BtNode& node, const AgentContext& context, f32 fixed_dt,
                             u32 depth);
    Status execute_task(NodeId id, const BtNode& node, const AgentContext& context, f32 fixed_dt,
                        u32 depth);
    Status execute_decorator(NodeId id, const BtNode& node, const AgentContext& context, f32 fixed_dt,
                             u32 depth);
    Status execute_task_body(NodeId id, const BtNode& node, const AgentContext& context, f32 fixed_dt,
                             u32 depth);

    void tick_services(NodeId host, const BtNode& node, const AgentContext& context, f32 fixed_dt);
    void run_service(NodeId id, const BtNode& node, const AgentContext& context);
    void reset_subtree(NodeId id);
    void abort_subtree(NodeId id, const AgentContext& context);
    [[nodiscard]] bool evaluate_condition(const ConditionSpec& condition,
                                          const AgentContext& context) const;
    [[nodiscard]] bool resolve_move_target(const TaskSpec& task, const AgentContext& context,
                                           Vec3& target) const;
    // Effective per-tick visit budget (see RuntimeConfig::max_steps_per_tick).
    [[nodiscard]] u32 step_limit() const noexcept;
    [[nodiscard]] bool tree_allows(NodeId id) const noexcept;
    // Defense in depth for hand-built or mutated trees: `valid()` already
    // bounds the root, but every index into memory_ with root() goes through
    // this check so a stale tree can never read out of bounds.
    [[nodiscard]] bool root_ready() const noexcept {
        return tree_ != nullptr && tree_->valid() && tree_->root() < memory_.size();
    }
    void rebuild_debug();

    const BehaviorTree* tree_ = nullptr;
    RuntimeConfig config_{};
    Array<NodeMemory> memory_;
    DebugSnapshot debug_{};
    f64 time_ = 0.0;
    u64 tick_count_ = 0;
    u32 steps_ = 0;
    bool budget_exhausted_ = false;
};

} // namespace whale::ai
