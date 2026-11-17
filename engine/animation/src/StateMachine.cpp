#include "whale/animation/StateMachine.h"

#include <algorithm>
#include <cmath>

namespace whale::anim {
namespace {

[[nodiscard]] Parameter* find_parameter(std::vector<Parameter>& parameters, u32 name_hash) {
    for (Parameter& parameter : parameters) {
        if (parameter.name_hash == name_hash) {
            return &parameter;
        }
    }
    return nullptr;
}

[[nodiscard]] const Parameter* find_parameter(const std::vector<Parameter>& parameters, u32 name_hash) {
    for (const Parameter& parameter : parameters) {
        if (parameter.name_hash == name_hash) {
            return &parameter;
        }
    }
    return nullptr;
}

} // namespace

void ParameterSet::set_float(u32 name_hash, f32 value) {
    if (Parameter* parameter = find_parameter(parameters, name_hash)) {
        parameter->type = ParameterType::Float;
        parameter->value = value;
        return;
    }
    parameters.push_back({name_hash, ParameterType::Float, value, false, false});
}

void ParameterSet::set_bool(u32 name_hash, bool value) {
    if (Parameter* parameter = find_parameter(parameters, name_hash)) {
        parameter->type = ParameterType::Bool;
        parameter->bool_value = value;
        return;
    }
    parameters.push_back({name_hash, ParameterType::Bool, 0.0f, value, false});
}

void ParameterSet::set_trigger(u32 name_hash) {
    if (Parameter* parameter = find_parameter(parameters, name_hash)) {
        parameter->type = ParameterType::Trigger;
        parameter->trigger = true;
        return;
    }
    parameters.push_back({name_hash, ParameterType::Trigger, 0.0f, false, true});
}

bool ParameterSet::has(u32 name_hash) const {
    return find_parameter(parameters, name_hash) != nullptr;
}

f32 ParameterSet::get_float(u32 name_hash) const {
    const Parameter* parameter = find_parameter(parameters, name_hash);
    return parameter != nullptr ? parameter->value : 0.0f;
}

bool ParameterSet::get_bool(u32 name_hash) const {
    const Parameter* parameter = find_parameter(parameters, name_hash);
    return parameter != nullptr && parameter->bool_value;
}

bool ParameterSet::get_trigger(u32 name_hash) const {
    const Parameter* parameter = find_parameter(parameters, name_hash);
    return parameter != nullptr && parameter->trigger;
}

void ParameterSet::consume_trigger(u32 name_hash) {
    if (Parameter* parameter = find_parameter(parameters, name_hash)) {
        parameter->trigger = false;
    }
}

bool evaluate_condition(const Condition& condition, const ParameterSet& parameters) {
    const Parameter* parameter = find_parameter(parameters.parameters, condition.parameter);
    if (parameter == nullptr) {
        return false;
    }
    if (parameter->type == ParameterType::Trigger) {
        return parameter->trigger;
    }
    const f32 value =
        parameter->type == ParameterType::Bool ? (parameter->bool_value ? 1.0f : 0.0f) : parameter->value;
    switch (condition.compare) {
    case CompareOp::Greater:
        return value > condition.value;
    case CompareOp::GreaterEqual:
        return value >= condition.value;
    case CompareOp::Less:
        return value < condition.value;
    case CompareOp::LessEqual:
        return value <= condition.value;
    case CompareOp::Equal:
        return std::fabs(value - condition.value) <= 1.0e-6f;
    case CompareOp::NotEqual:
        return std::fabs(value - condition.value) > 1.0e-6f;
    }
    return false;
}

bool update_state_machine(const StateMachine& machine, StateMachineRuntime& runtime, ParameterSet& parameters,
                          Player& player, f32 dt) {
    if (machine.states.empty()) {
        return false;
    }

    // An out-of-range current is treated exactly like an uninitialized runtime. A runtime
    // restored from a snapshot taken against a different (larger) state machine - or one an
    // embedder set by hand - names a state that does not exist here, and every transition keeps
    // `from` matching nothing, so the machine froze forever. Measured with current = 5 of 2
    // states and a satisfied 0 -> 1 transition: update_state_machine() returned false on every
    // frame and current stayed 5. Re-seeding from the default state recovers instead.
    if (!runtime.initialized || runtime.current >= machine.states.size()) {
        runtime.current = machine.default_state < machine.states.size() ? machine.default_state : 0;
        runtime.elapsed = 0.0f;
        runtime.initialized = true;
        const State& state = machine.states[runtime.current];
        player.set_speed(state.speed);
        player.play(state.clip, 0.0f, true);
    } else {
        runtime.elapsed += std::max(dt, 0.0f);
    }

    const Transition* best = nullptr;
    usize best_index = 0;
    for (usize index = 0; index < machine.transitions.size(); ++index) {
        const Transition& transition = machine.transitions[index];
        if (transition.from != runtime.current || transition.to >= machine.states.size()) {
            continue;
        }
        if (transition.has_exit_time && runtime.elapsed < transition.exit_time) {
            continue;
        }
        bool passes = true;
        for (const Condition& condition : transition.conditions) {
            if (!evaluate_condition(condition, parameters)) {
                passes = false;
                break;
            }
        }
        if (!passes) {
            continue;
        }
        if (best == nullptr || transition.priority > best->priority ||
            (transition.priority == best->priority && index < best_index)) {
            best = &transition;
            best_index = index;
        }
    }

    if (best == nullptr) {
        return false;
    }

    if (best->consume_trigger) {
        for (const Condition& condition : best->conditions) {
            parameters.consume_trigger(condition.parameter);
        }
    }

    runtime.current = best->to;
    runtime.elapsed = 0.0f;
    const State& state = machine.states[runtime.current];
    player.set_speed(state.speed);
    player.play(state.clip, best->duration, best->reset_target);
    return true;
}

} // namespace whale::anim
