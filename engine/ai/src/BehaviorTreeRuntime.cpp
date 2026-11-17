#include "whale/ai/BehaviorTreeRuntime.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>

namespace whale::ai {

namespace {

constexpr f64 kTimeEpsilon = 1.0e-9;

[[nodiscard]] bool terminal(Status status) noexcept {
    return status == Status::Success || status == Status::Failure || status == Status::Aborted;
}

[[nodiscard]] f32 horizontal_distance(const Vec3& a, const Vec3& b) noexcept {
    const f32 dx = a.x - b.x;
    const f32 dz = a.z - b.z;
    return std::sqrt(dx * dx + dz * dz);
}

[[nodiscard]] bool compare_values(const BlackboardValue& current, CompareOp op,
                                  const BlackboardValue& expected) noexcept {
    if (current.type != expected.type) {
        return false;
    }
    switch (current.type) {
    case BlackboardKeyType::Bool:
        switch (op) {
        case CompareOp::Equal:
            return current.bool_value == expected.bool_value;
        case CompareOp::NotEqual:
            return current.bool_value != expected.bool_value;
        default:
            return false;
        }
    case BlackboardKeyType::Int:
        switch (op) {
        case CompareOp::Equal:
            return current.int_value == expected.int_value;
        case CompareOp::NotEqual:
            return current.int_value != expected.int_value;
        case CompareOp::Less:
            return current.int_value < expected.int_value;
        case CompareOp::LessEqual:
            return current.int_value <= expected.int_value;
        case CompareOp::Greater:
            return current.int_value > expected.int_value;
        case CompareOp::GreaterEqual:
            return current.int_value >= expected.int_value;
        default:
            return false;
        }
    case BlackboardKeyType::Float:
        switch (op) {
        case CompareOp::Equal:
            return current.float_value == expected.float_value;
        case CompareOp::NotEqual:
            return current.float_value != expected.float_value;
        case CompareOp::Less:
            return current.float_value < expected.float_value;
        case CompareOp::LessEqual:
            return current.float_value <= expected.float_value;
        case CompareOp::Greater:
            return current.float_value > expected.float_value;
        case CompareOp::GreaterEqual:
            return current.float_value >= expected.float_value;
        default:
            return false;
        }
    case BlackboardKeyType::Vec3:
        switch (op) {
        case CompareOp::Equal:
            return current.vec3_value.x == expected.vec3_value.x &&
                   current.vec3_value.y == expected.vec3_value.y &&
                   current.vec3_value.z == expected.vec3_value.z;
        case CompareOp::NotEqual:
            return !(current.vec3_value.x == expected.vec3_value.x &&
                     current.vec3_value.y == expected.vec3_value.y &&
                     current.vec3_value.z == expected.vec3_value.z);
        default:
            return false;
        }
    case BlackboardKeyType::Entity:
        switch (op) {
        case CompareOp::Equal:
            return current.entity_value == expected.entity_value;
        case CompareOp::NotEqual:
            return current.entity_value != expected.entity_value;
        default:
            return false;
        }
    case BlackboardKeyType::String:
        switch (op) {
        case CompareOp::Equal:
            return current.string_value == expected.string_value;
        case CompareOp::NotEqual:
            return current.string_value != expected.string_value;
        default:
            return false;
        }
    }
    return false;
}

} // namespace

const char* status_name(Status status) noexcept {
    switch (status) {
    case Status::Idle:
        return "Idle";
    case Status::Running:
        return "Running";
    case Status::Success:
        return "Success";
    case Status::Failure:
        return "Failure";
    case Status::Aborted:
        return "Aborted";
    }
    return "Unknown";
}

BehaviorTreeRuntime::BehaviorTreeRuntime(const BehaviorTree* tree, RuntimeConfig config) {
    config_ = config;
    set_tree(tree);
}

void BehaviorTreeRuntime::set_tree(const BehaviorTree* tree) {
    tree_ = tree;
    reset();
}

void BehaviorTreeRuntime::reset() {
    memory_.clear();
    if (tree_ != nullptr && tree_->valid()) {
        memory_.resize(tree_->node_count());
    }
    time_ = 0.0;
    tick_count_ = 0;
    steps_ = 0;
    budget_exhausted_ = false;
    debug_ = DebugSnapshot{};
    debug_.statuses.resize(memory_.size());
}

Status BehaviorTreeRuntime::root_status() const {
    if (!root_ready()) {
        return Status::Idle;
    }
    return memory_[tree_->root()].status;
}

Status BehaviorTreeRuntime::node_status(NodeId id) const {
    if (id >= memory_.size()) {
        return Status::Idle;
    }
    return memory_[id].status;
}

Status BehaviorTreeRuntime::tick(const AgentContext& context, f32 fixed_dt) {
    if (!root_ready()) {
        return Status::Idle;
    }
    const f32 dt = std::isfinite(fixed_dt) && fixed_dt > 0.0f ? fixed_dt : 0.0f;
    time_ += static_cast<f64>(dt);
    steps_ = 0;
    budget_exhausted_ = false;

    if (terminal(memory_[tree_->root()].status)) {
        reset_subtree(tree_->root());
    }

    const Status status = execute(tree_->root(), context, dt, 0);
    ++tick_count_;
    rebuild_debug();
    return status;
}

void BehaviorTreeRuntime::abort(const AgentContext& context) {
    if (!root_ready()) {
        return;
    }
    abort_subtree(tree_->root(), context);
    if (memory_[tree_->root()].status == Status::Running) {
        memory_[tree_->root()].status = Status::Aborted;
    }
    rebuild_debug();
}

bool BehaviorTreeRuntime::tree_allows(NodeId id) const noexcept {
    return tree_ != nullptr && tree_->has_node(id) && id < memory_.size();
}

u32 BehaviorTreeRuntime::step_limit() const noexcept {
    // A valid tree must always be able to finish one pass over itself.
    // `kMaxTreeNodes` (4096) is far above the default 512-step budget, so a wide
    // but perfectly valid parallel node would otherwise exhaust the budget and
    // fail every tick. One pass visits each node at most once, so node_count + 1
    // is the smallest limit that cannot truncate valid work; an infinite loop
    // still terminates on exactly the same bound.
    const u32 one_pass = static_cast<u32>(memory_.size()) + 1u;
    return config_.max_steps_per_tick > one_pass ? config_.max_steps_per_tick : one_pass;
}

Status BehaviorTreeRuntime::execute(NodeId id, const AgentContext& context, f32 fixed_dt, u32 depth) {
    if (!tree_allows(id)) {
        return Status::Failure;
    }
    if (budget_exhausted_) {
        return Status::Failure;
    }
    if (++steps_ > step_limit()) {
        budget_exhausted_ = true;
        if (config_.log_budget_exhaustion) {
            WHALE_LOG_WARN("ai.behavior_tree", "step budget exhausted after {} visits; aborting tree",
                         step_limit());
        }
        abort_subtree(tree_->root(), context);
        memory_[tree_->root()].status = Status::Failure;
        return Status::Failure;
    }
    if (depth > config_.max_depth) {
        // Validation should make this unreachable for authored trees.
        budget_exhausted_ = true;
        abort_subtree(tree_->root(), context);
        memory_[tree_->root()].status = Status::Failure;
        return Status::Failure;
    }

    const BtNode& node = tree_->node(id);
    tick_services(id, node, context, fixed_dt);

    switch (node.type) {
    case NodeType::Composite:
        return execute_composite(id, node, context, fixed_dt, depth);
    case NodeType::Task:
        return execute_task(id, node, context, fixed_dt, depth);
    case NodeType::Decorator:
        return execute_decorator(id, node, context, fixed_dt, depth);
    case NodeType::Service:
        return Status::Failure;
    }
    return Status::Failure;
}

Status BehaviorTreeRuntime::execute_composite(NodeId id, const BtNode& node,
                                              const AgentContext& context, f32 fixed_dt, u32 depth) {
    NodeMemory& memory = memory_[id];
    if (memory.status == Status::Idle) {
        memory.status = Status::Running;
        memory.cursor = 0;
    }

    if (node.composite == CompositeType::Parallel) {
        bool any_running = false;
        bool any_success = false;
        bool any_failure = false;
        for (NodeId child : node.children) {
            if (!tree_allows(child)) {
                memory.status = Status::Failure;
                return Status::Failure;
            }
            Status child_status = memory_[child].status;
            if (child_status == Status::Success) {
                any_success = true;
                continue;
            }
            if (child_status == Status::Failure || child_status == Status::Aborted) {
                any_failure = true;
                continue;
            }
            if (terminal(child_status)) {
                reset_subtree(child);
            }
            child_status = execute(child, context, fixed_dt, depth + 1);
            if (child_status == Status::Running) {
                any_running = true;
            } else if (child_status == Status::Success) {
                any_success = true;
            } else {
                any_failure = true;
            }
            if (budget_exhausted_) {
                break;
            }
        }

        if (budget_exhausted_) {
            return Status::Failure;
        }

        if (node.parallel == ParallelPolicy::RequireAll) {
            if (any_failure) {
                for (NodeId child : node.children) {
                    if (memory_[child].status == Status::Running) {
                        abort_subtree(child, context);
                    }
                }
                memory.status = Status::Failure;
                return Status::Failure;
            }
            if (!any_running && any_success) {
                memory.status = Status::Success;
                return Status::Success;
            }
            memory.status = Status::Running;
            return Status::Running;
        }

        // RequireOne.
        if (any_success) {
            for (NodeId child : node.children) {
                if (memory_[child].status == Status::Running) {
                    abort_subtree(child, context);
                }
            }
            memory.status = Status::Success;
            return Status::Success;
        }
        if (any_running) {
            memory.status = Status::Running;
            return Status::Running;
        }
        memory.status = Status::Failure;
        return Status::Failure;
    }

    if (node.composite == CompositeType::Sequence) {
        while (memory.cursor < node.children.size()) {
            const NodeId child = node.children[memory.cursor];
            if (!tree_allows(child)) {
                memory.status = Status::Failure;
                return Status::Failure;
            }
            if (terminal(memory_[child].status)) {
                reset_subtree(child);
            }
            const Status child_status = execute(child, context, fixed_dt, depth + 1);
            if (budget_exhausted_) {
                return Status::Failure;
            }
            if (child_status == Status::Running) {
                memory.status = Status::Running;
                return Status::Running;
            }
            if (child_status == Status::Success) {
                ++memory.cursor;
                continue;
            }
            memory.status = child_status == Status::Aborted ? Status::Aborted : Status::Failure;
            return memory.status;
        }
        memory.status = Status::Success;
        return Status::Success;
    }

    // Selector is reactive: while a lower-priority child is running, earlier
    // children are re-evaluated each tick. If one becomes eligible again it
    // aborts the running lower-priority branch and takes over. This is what
    // lets a "chase when visible" branch preempt a patrol branch.
    if (memory.status == Status::Running && memory.cursor > 0) {
        for (usize earlier_index = 0; earlier_index < memory.cursor; ++earlier_index) {
            const NodeId earlier = node.children[earlier_index];
            if (!tree_allows(earlier)) {
                memory.status = Status::Failure;
                return Status::Failure;
            }
            if (terminal(memory_[earlier].status)) {
                reset_subtree(earlier);
            }
            const Status earlier_status = execute(earlier, context, fixed_dt, depth + 1);
            if (budget_exhausted_) {
                return Status::Failure;
            }
            if (earlier_status == Status::Running || earlier_status == Status::Success) {
                const NodeId lower = node.children[memory.cursor];
                if (memory_[lower].status == Status::Running) {
                    abort_subtree(lower, context);
                }
                memory.cursor = earlier_index;
                memory.status = earlier_status;
                return earlier_status;
            }
        }
    }

    // Selector.
    while (memory.cursor < node.children.size()) {
        const NodeId child = node.children[memory.cursor];
        if (!tree_allows(child)) {
            memory.status = Status::Failure;
            return Status::Failure;
        }
        if (terminal(memory_[child].status)) {
            reset_subtree(child);
        }
        const Status child_status = execute(child, context, fixed_dt, depth + 1);
        if (budget_exhausted_) {
            return Status::Failure;
        }
        if (child_status == Status::Running) {
            memory.status = Status::Running;
            return Status::Running;
        }
        if (child_status == Status::Success) {
            memory.status = Status::Success;
            return Status::Success;
        }
        ++memory.cursor;
    }
    memory.status = Status::Failure;
    return Status::Failure;
}

Status BehaviorTreeRuntime::execute_decorator(NodeId id, const BtNode& node,
                                              const AgentContext& context, f32 fixed_dt, u32 depth) {
    NodeMemory& memory = memory_[id];
    if (node.children.size() != 1) {
        memory.status = Status::Failure;
        return Status::Failure;
    }
    const NodeId child = node.children[0];
    if (!tree_allows(child)) {
        memory.status = Status::Failure;
        return Status::Failure;
    }
    if (terminal(memory_[child].status)) {
        reset_subtree(child);
    }

    switch (node.decorator.type) {
    case DecoratorType::Condition: {
        const bool child_running = memory_[child].status == Status::Running;
        if (!child_running || node.decorator.abort_on_condition_failure) {
            if (!evaluate_condition(node.decorator.condition, context)) {
                if (child_running) {
                    abort_subtree(child, context);
                }
                memory.status = Status::Failure;
                return Status::Failure;
            }
        }
        const Status status = execute(child, context, fixed_dt, depth + 1);
        memory.status = status;
        return status;
    }
    case DecoratorType::Cooldown: {
        if (time_ - memory.last_used < static_cast<f64>(node.decorator.cooldown) - kTimeEpsilon) {
            memory.status = Status::Failure;
            return Status::Failure;
        }
        const Status status = execute(child, context, fixed_dt, depth + 1);
        if (status == Status::Success) {
            memory.last_used = time_;
        }
        memory.status = status;
        return status;
    }
    case DecoratorType::Inverter: {
        const Status status = execute(child, context, fixed_dt, depth + 1);
        Status result = status;
        if (status == Status::Success) {
            result = Status::Failure;
        } else if (status == Status::Failure) {
            result = Status::Success;
        }
        memory.status = result;
        return result;
    }
    case DecoratorType::Loop: {
        if (memory.status == Status::Idle) {
            memory.counter = 0;
        }
        while (true) {
            if (terminal(memory_[child].status)) {
                reset_subtree(child);
            }
            const Status status = execute(child, context, fixed_dt, depth + 1);
            if (status == Status::Running) {
                memory.status = Status::Running;
                return Status::Running;
            }
            if (status != Status::Success) {
                memory.status = status;
                return status;
            }
            ++memory.counter;
            if (node.decorator.loops != 0 && memory.counter >= node.decorator.loops) {
                memory.status = Status::Success;
                return Status::Success;
            }
            if (budget_exhausted_) {
                return Status::Failure;
            }
            reset_subtree(child);
            // An infinite loop is bounded by the runtime step budget.
        }
    }
    }
    memory.status = Status::Failure;
    return Status::Failure;
}

Status BehaviorTreeRuntime::execute_task(NodeId id, const BtNode& node, const AgentContext& context,
                                         f32 fixed_dt, u32 /*depth*/) {
    NodeMemory& memory = memory_[id];
    const TaskSpec& task = node.task;

    if (memory.status == Status::Idle) {
        memory.timer = 0.0f;
        memory.target_valid = false;

        switch (task.type) {
        case TaskType::Wait:
            // The activation tick counts as elapsed time, so Wait(0.1) at a
            // 0.1 s step completes on its first tick instead of its second.
            memory.timer = fixed_dt;
            memory.status = memory.timer + 1.0e-6f >= task.duration ? Status::Success
                                                                   : Status::Running;
            break;
        case TaskType::PlayAnimation:
            // The animation has to start on the activation tick. Without a
            // bridge to play it the task fails instead of reporting Success for
            // something that never happened (see AgentContext).
            if (!context.play_animation) {
                memory.status = Status::Failure;
                return memory.status;
            }
            context.play_animation(context.entity, task.animation);
            memory.timer = fixed_dt;
            memory.status = memory.timer + 1.0e-6f >= task.duration ? Status::Success
                                                                   : Status::Running;
            break;
        case TaskType::SetBlackboard:
            if (context.blackboard == nullptr ||
                !context.blackboard->set_value(task.key, task.value)) {
                memory.status = Status::Failure;
                return memory.status;
            }
            memory.status = Status::Success;
            return memory.status;
        case TaskType::MoveTo: {
            Vec3 target;
            if (!resolve_move_target(task, context, target)) {
                memory.status = Status::Failure;
                return memory.status;
            }
            memory.target = target;
            memory.target_valid = true;

            if (horizontal_distance(context.position, target) <= task.tolerance) {
                memory.status = Status::Success;
                return memory.status;
            }

            if (context.navmesh != nullptr) {
                navigation::NavPathQuerySettings settings;
                const navigation::NavPath path =
                    context.navmesh->find_path(context.position, target, settings);
                if (path.status == navigation::NavPathStatus::Failed ||
                    path.status == navigation::NavPathStatus::Invalid) {
                    memory.status = Status::Failure;
                    return memory.status;
                }
                if (path.status == navigation::NavPathStatus::Partial) {
                    const Vec3 end = path.points.empty() ? context.position : path.points.back();
                    const f32 miss = horizontal_distance(end, target);
                    if (miss > std::max(task.tolerance * 2.0f, 1.0f)) {
                        memory.status = Status::Failure;
                        return memory.status;
                    }
                }
            }

            // Nothing can report progress without the callback, so the task
            // would stay Running forever and a Selector above it would never
            // fall through. Fail cleanly instead (see AgentContext). This is
            // what an entity without a NavAgentComponent now hits.
            if (!context.request_move) {
                memory.status = Status::Failure;
                return memory.status;
            }
            context.request_move(context.entity, target, task.move_speed);
            memory.status = Status::Running;
            return memory.status;
        }
        }
        return memory.status;
    }

    if (memory.status != Status::Running) {
        return memory.status;
    }

    switch (task.type) {
    case TaskType::Wait:
        memory.timer += fixed_dt;
        if (memory.timer + 1.0e-6f >= task.duration) {
            memory.status = Status::Success;
        }
        break;
    case TaskType::PlayAnimation:
        memory.timer += fixed_dt;
        if (memory.timer + 1.0e-6f >= task.duration) {
            memory.status = Status::Success;
        }
        break;
    case TaskType::SetBlackboard:
        memory.status = Status::Success;
        break;
    case TaskType::MoveTo:
        if (memory.target_valid &&
            horizontal_distance(context.position, memory.target) <= task.tolerance) {
            if (context.cancel_move) {
                context.cancel_move(context.entity);
            }
            memory.status = Status::Success;
        }
        break;
    }
    return memory.status;
}

void BehaviorTreeRuntime::tick_services(NodeId /*host*/, const BtNode& node,
                                        const AgentContext& context, f32 fixed_dt) {
    if (node.services.empty() || fixed_dt <= 0.0f) {
        return;
    }
    for (NodeId service_id : node.services) {
        if (!tree_allows(service_id)) {
            continue;
        }
        const BtNode& service = tree_->node(service_id);
        if (service.type != NodeType::Service) {
            continue;
        }
        NodeMemory& memory = memory_[service_id];
        // Advance the cadence at most once per tick. A host can be visited several times
        // inside one tick (a Loop re-runs its body, a Selector re-evaluates its earlier
        // children), and adding fixed_dt per visit made the service fire N times faster
        // than its interval - a 3-iteration Loop tripled the rate.
        if (memory.service_visit_tick == tick_count_) {
            continue;
        }
        memory.service_visit_tick = tick_count_;
        memory.service_accumulator += static_cast<f64>(fixed_dt);
        const f64 interval = static_cast<f64>(service.service.interval);
        // A very large frame delta cannot schedule an unbounded burst.
        u32 budget = 64;
        while (memory.service_accumulator + kTimeEpsilon >= interval && budget > 0) {
            memory.service_accumulator -= interval;
            ++memory.service_ticks;
            ++debug_.service_ticks;
            run_service(service_id, service, context);
            --budget;
        }
        if (budget == 0) {
            memory.service_accumulator = 0.0;
        }
    }
}

void BehaviorTreeRuntime::run_service(NodeId /*id*/, const BtNode& node,
                                      const AgentContext& context) {
    if (node.service.type == ServiceType::SetBlackboard) {
        if (context.blackboard != nullptr) {
            (void)context.blackboard->set_value(node.service.key, node.service.value);
        }
    }
}

void BehaviorTreeRuntime::reset_subtree(NodeId id) {
    if (!tree_allows(id)) {
        return;
    }
    NodeMemory& memory = memory_[id];
    // Cooldowns are deliberately not cleared: they are wall-clock state of the
    // node, not activation state.
    memory.status = Status::Idle;
    memory.cursor = 0;
    memory.counter = 0;
    memory.timer = 0.0f;
    memory.target = Vec3{};
    memory.target_valid = false;
    memory.service_accumulator = 0.0;
    memory.service_ticks = 0;

    const BtNode& node = tree_->node(id);
    for (NodeId child : node.children) {
        reset_subtree(child);
    }
    // Services are deliberately not touched here. `service_accumulator` is wall-clock
    // state, exactly like a cooldown: a tree that completes inside a tick is reset at
    // the start of the next tick, and a Loop re-runs its body every iteration, so
    // zeroing the accumulator on every reset keeps it from ever reaching the interval
    // and the service silently never fires. Only reset() (full rebind) clears cadence.
}

void BehaviorTreeRuntime::abort_subtree(NodeId id, const AgentContext& context) {
    if (!tree_allows(id)) {
        return;
    }
    NodeMemory& memory = memory_[id];
    const BtNode& node = tree_->node(id);
    if (memory.status == Status::Running) {
        if (node.type == NodeType::Task && node.task.type == TaskType::MoveTo &&
            memory.target_valid && context.cancel_move) {
            context.cancel_move(context.entity);
        }
        memory.status = Status::Aborted;
        memory.target_valid = false;
    }
    for (NodeId child : node.children) {
        abort_subtree(child, context);
    }
    // Service cadence survives an abort for the same reason it survives a reset: a
    // Parallel policy aborts the losing branches every tick, and clearing the
    // accumulator there would permanently starve their services.
}

bool BehaviorTreeRuntime::evaluate_condition(const ConditionSpec& condition,
                                             const AgentContext& context) const {
    if (context.blackboard == nullptr) {
        return false;
    }
    if (condition.op == CompareOp::IsSet) {
        return context.blackboard->is_set(condition.key);
    }
    if (condition.op == CompareOp::IsNotSet) {
        return !context.blackboard->is_set(condition.key);
    }

    BlackboardValue current;
    if (!context.blackboard->get_value(condition.key, current)) {
        return false;
    }
    return compare_values(current, condition.op, condition.value);
}

bool BehaviorTreeRuntime::resolve_move_target(const TaskSpec& task, const AgentContext& context,
                                              Vec3& target) const {
    if (!task.target_from_key) {
        target = task.target;
        return true;
    }
    if (context.blackboard == nullptr) {
        return false;
    }
    return context.blackboard->get_vec3(task.target_key, target);
}

void BehaviorTreeRuntime::rebuild_debug() {
    debug_.statuses.resize(memory_.size());
    for (usize index = 0; index < memory_.size(); ++index) {
        debug_.statuses[index] = memory_[index].status;
    }
    debug_.steps_last_tick = steps_;
    debug_.budget_exhausted = budget_exhausted_;
    debug_.root_status = root_status();
    debug_.tick = tick_count_;

    debug_.active_path.clear();
    if (!root_ready()) {
        return;
    }

    NodeId current = tree_->root();
    u32 guard = 0;
    while (tree_allows(current) && guard <= config_.max_depth) {
        debug_.active_path.push_back(current);
        const BtNode& node = tree_->node(current);
        const NodeMemory& memory = memory_[current];
        if (node.type == NodeType::Task || node.type == NodeType::Service) {
            break;
        }
        if (node.type == NodeType::Decorator) {
            if (node.children.empty()) {
                break;
            }
            current = node.children[0];
            ++guard;
            continue;
        }

        if (node.children.empty()) {
            break;
        }
        if (node.composite == CompositeType::Parallel) {
            NodeId running = kInvalidNodeId;
            for (NodeId child : node.children) {
                if (memory_[child].status == Status::Running) {
                    running = child;
                    break;
                }
            }
            if (running == kInvalidNodeId) {
                break;
            }
            current = running;
            ++guard;
            continue;
        }

        if (memory.status == Status::Running && memory.cursor < node.children.size()) {
            current = node.children[memory.cursor];
            ++guard;
            continue;
        }
        break;
    }
}

} // namespace whale::ai
