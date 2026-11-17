#pragma once

#include "whale/animation/Clip.h"
#include "whale/animation/Player.h"

#include <vector>

namespace whale::anim {

enum class ParameterType : u8 {
    Float,
    Bool,
    Trigger,
};

enum class CompareOp : u8 {
    Greater,
    GreaterEqual,
    Less,
    LessEqual,
    Equal,
    NotEqual,
};

struct Parameter {
    u32 name_hash = 0;
    ParameterType type = ParameterType::Float;
    f32 value = 0.0f;
    bool bool_value = false;
    bool trigger = false;
};

// Float/bool values are a snapshot readable by transitions. Triggers are
// consumed by the transition that fires with consume_trigger.
class ParameterSet {
public:
    void set_float(u32 name_hash, f32 value);
    void set_bool(u32 name_hash, bool value);
    void set_trigger(u32 name_hash);

    [[nodiscard]] bool has(u32 name_hash) const;
    [[nodiscard]] f32 get_float(u32 name_hash) const;
    [[nodiscard]] bool get_bool(u32 name_hash) const;
    [[nodiscard]] bool get_trigger(u32 name_hash) const;
    void consume_trigger(u32 name_hash);

    std::vector<Parameter> parameters;
};

struct Condition {
    u32 parameter = 0;
    CompareOp compare = CompareOp::Equal;
    f32 value = 0.0f;
};

struct Transition {
    u16 from = 0;
    u16 to = 0;
    std::vector<Condition> conditions;
    f32 duration = 0.0f;
    u8 priority = 0;
    bool has_exit_time = false;
    f32 exit_time = 0.0f;
    bool reset_target = true;
    bool consume_trigger = false;
};

struct State {
    u32 name_hash = 0;
    u16 clip = 0;
    f32 speed = 1.0f;
    bool loop = true;
};

struct StateMachine {
    std::vector<State> states;
    std::vector<Transition> transitions;
    u16 default_state = 0;
};

struct StateMachineRuntime {
    u16 current = 0;
    f32 elapsed = 0.0f;
    bool initialized = false;
};

// Evaluates at most one outgoing transition, sorted by priority descending then
// declaration order. Returns true when a transition fired.
bool update_state_machine(const StateMachine& machine, StateMachineRuntime& runtime, ParameterSet& parameters,
                          Player& player, f32 dt);

// Compares a condition against the current parameter snapshot.
[[nodiscard]] bool evaluate_condition(const Condition& condition, const ParameterSet& parameters);

} // namespace whale::anim
