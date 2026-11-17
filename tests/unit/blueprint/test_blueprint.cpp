#include "whale/blueprint/Compiler.h"
#include "whale/blueprint/Debugger.h"
#include "whale/blueprint/Graph.h"
#include "whale/blueprint/GraphIO.h"
#include "whale/blueprint/Runtime.h"
#include "whale/blueprint/VM.h"
#include "test_framework.h"
#include "test_paths.h"

#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace whale;
using namespace whale::blueprint;

namespace {

Node* find_node(Graph& graph, NodeKind kind, f32 min_x = -1.0e9f) {
    for (Node& node : graph.nodes) {
        if (node.kind == kind && node.x >= min_x) {
            return &node;
        }
    }
    return nullptr;
}

struct DoorCounters {
    int open = 0;
    int closed = 0;
    f64 last_delta = 0.0;
};

void register_door_natives(NativeLibrary& library, DoorCounters* counters) {
    library.add("door.open", {ValueType::Float}, ValueType::None, false,
                [counters](const Value* args, u32 count) {
                    if (counters != nullptr) {
                        ++counters->open;
                        counters->last_delta = count > 0 ? args[0].as_float() : 0.0;
                    }
                    return Value::none();
                });
    library.add("door.closed", {}, ValueType::None, false,
                [counters](const Value*, u32) {
                    if (counters != nullptr) {
                        ++counters->closed;
                    }
                    return Value::none();
                });
}

struct DemoRun {
    std::vector<Value> variables;
    u32 instructions = 0;
    int open = 0;
    int closed = 0;
};

DemoRun run_demo_ticks(u32 ticks) {
    DemoRun run;
    Runtime runtime;
    DoorCounters counters;
    register_door_natives(runtime.natives(), &counters);
    const u64 asset = runtime.add_asset("BP_Demo", build_demo_door_graph());
    const InstanceId instance = runtime.spawn(asset);
    (void)runtime.begin_play();
    for (u32 index = 0; index < ticks; ++index) {
        const RunReport report = runtime.tick(1.0f / 60.0f);
        run.instructions += report.instructions;
    }
    const BlueprintInstance* found = runtime.find_instance(instance);
    run.variables = found != nullptr ? found->vm.variable_values() : std::vector<Value>{};
    run.open = counters.open;
    run.closed = counters.closed;
    return run;
}

Graph build_function_graph() {
    Graph graph;
    graph.kind = GraphKind::Function;
    graph.name = "F_AddOne";
    graph.id = graph.allocate_guid();
    Node& entry = add_function_entry(graph, "AddOne", 30.0f, 40.0f);
    add_pin(graph, entry, "Value", PinType::Int, PinDirection::Output, Literal::of_int(0), true);
    Node& one = add_literal(graph, Literal::of_int(1), 30.0f, 200.0f);
    Node& add = add_arithmetic(graph, ArithmeticOp::Add, PinType::Int, 280.0f, 120.0f);
    Node& result = add_function_result(graph, PinType::Int, 520.0f, 40.0f);
    const Pin* value = node_pin(entry, "Value", PinDirection::Output);
    const Pin* literal = node_pin(one, "value", PinDirection::Output);
    const Pin* a = node_pin(add, "a", PinDirection::Input);
    const Pin* b = node_pin(add, "b", PinDirection::Input);
    const Pin* sum = node_pin(add, "result", PinDirection::Output);
    const Pin* ret = node_pin(result, "return", PinDirection::Input);
    const Pin* then = node_pin(entry, "then", PinDirection::Output);
    const Pin* exec = node_pin(result, "exec", PinDirection::Input);
    CHECK(graph.connect(value->id, a->id));
    CHECK(graph.connect(literal->id, b->id));
    CHECK(graph.connect(sum->id, ret->id));
    CHECK(graph.connect(then->id, exec->id));
    return graph;
}

// Builds "BeginPlay -> Set Gold = <arithmetic op>(left, right)" and runs it once.
RunReport run_int_arithmetic(ArithmeticOp op, i64 left_value, i64 right_value, Value* out_value) {
    Graph graph;
    graph.kind = GraphKind::Event;
    graph.name = "BP_IntArith";
    graph.id = graph.allocate_guid();
    Node& event = add_event_node(graph, EventKind::BeginPlay, "BeginPlay", 0.0f, 0.0f);
    Variable& gold = add_variable(graph, "Gold", ValueType::Int);
    Node& setter = add_variable_set(graph, gold.id, 200.0f, 0.0f);
    Node& left = add_literal(graph, Literal::of_int(left_value), 0.0f, 200.0f);
    Node& right = add_literal(graph, Literal::of_int(right_value), 0.0f, 300.0f);
    Node& arithmetic = add_arithmetic(graph, op, PinType::Int, 200.0f, 250.0f);
    CHECK(graph.connect(node_pin(event, "then", PinDirection::Output)->id,
                        node_pin(setter, "exec", PinDirection::Input)->id));
    CHECK(graph.connect(node_pin(left, "value", PinDirection::Output)->id,
                        node_pin(arithmetic, "a", PinDirection::Input)->id));
    CHECK(graph.connect(node_pin(right, "value", PinDirection::Output)->id,
                        node_pin(arithmetic, "b", PinDirection::Input)->id));
    CHECK(graph.connect(node_pin(arithmetic, "result", PinDirection::Output)->id,
                        node_pin(setter, "value", PinDirection::Input)->id));

    Runtime runtime;
    const u64 asset = runtime.add_asset("BP_IntArith", graph);
    const InstanceId instance = runtime.spawn(asset);
    RunReport report = runtime.begin_play();
    const BlueprintInstance* found = runtime.find_instance(instance);
    if (out_value != nullptr && found != nullptr && !found->vm.variable_values().empty()) {
        *out_value = found->vm.variable_values()[0];
    }
    return report;
}

} // namespace

TEST_CASE(blueprint_int_arithmetic_never_traps_the_process) {
    // INT64_MIN / -1 is the quotient the CPU refuses: the hardware raises #DE and the
    // process dies on SIGFPE, so a graph holding those two literals crashed the game
    // instead of reporting a VM error. Add/Subtract/Multiply wrap at 64 bits, which is
    // what the two's-complement result has always been, now without signed overflow.
    Value value;
    const RunReport overflow = run_int_arithmetic(ArithmeticOp::Divide,
                                                  std::numeric_limits<i64>::min(), -1, &value);
    CHECK(!overflow.errors.empty());

    const RunReport wrapped_add =
        run_int_arithmetic(ArithmeticOp::Add, std::numeric_limits<i64>::max(), 1, &value);
    CHECK(wrapped_add.errors.empty());
    CHECK(value.as_int() == std::numeric_limits<i64>::min());

    const RunReport wrapped_multiply =
        run_int_arithmetic(ArithmeticOp::Multiply, std::numeric_limits<i64>::max(), 2, &value);
    CHECK(wrapped_multiply.errors.empty());
    CHECK(value.as_int() == -2);

    const RunReport division_by_zero = run_int_arithmetic(ArithmeticOp::Divide, 8, 0, &value);
    CHECK(!division_by_zero.errors.empty());

    const RunReport ordinary = run_int_arithmetic(ArithmeticOp::Divide, -8, -1, &value);
    CHECK(ordinary.errors.empty());
    CHECK(value.as_int() == 8);
}

TEST_CASE(blueprint_graph_json_rejects_hostile_input_without_crashing) {
    // The reader is recursive descent over a file that can come from anywhere. Deep
    // nesting used to overflow the stack around 2000 open brackets and kill the
    // process; a number that runs to the end of the buffer, a number JSON forbids
    // (hex, nan, infinity) and a truncated document must all be rejected instead.
    std::string deep(5000, '[');
    deep += std::string(5000, ']');
    const std::string cases[] = {
        deep,
        R"({"format": 1e999})",
        R"({"format": 0x10})",
        R"({"format": nan})",
        R"({"format": -})",
        "{\"a\": 1}",
        "",
        "{",
        R"("text")",
        "12345",
    };
    for (const std::string& text : cases) {
        Graph graph;
        std::string error;
        CHECK(!graph_from_json(text, graph, &error));
        CHECK(!error.empty());
    }

    // A number at the very end of a view that is not NUL terminated.
    const std::string tail = R"({"format": 1)";
    const std::string_view view(tail.data(), tail.size());
    Graph graph;
    std::string error;
    CHECK(!graph_from_json(view, graph, &error));

    // The shallow nesting a real graph uses still loads.
    Graph demo = build_demo_door_graph();
    Graph loaded;
    REQUIRE(graph_from_json(graph_to_json(demo), loaded, &error));
}

TEST_CASE(blueprint_graph_json_roundtrip_is_byte_stable) {
    Graph graph = build_demo_door_graph();
    const std::vector<Diagnostic> diagnostics = validate_graph(graph);
    CHECK(!has_errors(diagnostics));
    const std::string first = graph_to_json(graph);
    Graph loaded;
    std::string error;
    REQUIRE(graph_from_json(first, loaded, &error));
    CHECK(error.empty());
    CHECK(loaded.id == graph.id);
    CHECK(loaded.kind == graph.kind);
    CHECK(loaded.name == graph.name);
    CHECK(loaded.nodes.size() == graph.nodes.size());
    CHECK(loaded.links.size() == graph.links.size());
    CHECK(loaded.variables.size() == graph.variables.size());
    const std::string second = graph_to_json(loaded);
    CHECK(first == second);
    CHECK(!has_errors(validate_graph(loaded)));

    // Coordinates are written as f64 text and read back through the same path.
    graph.nodes.front().x = -1234.5f;
    graph.nodes.front().y = 0.001f;
    Graph placed;
    REQUIRE(graph_from_json(graph_to_json(graph), placed, &error));
    CHECK(placed.nodes.front().x == -1234.5f);
    CHECK(placed.nodes.front().y == 0.001f);
    const std::string moved = graph_to_json(graph);

    const auto path =
        test::process_temp_directory("whale_blueprint_roundtrip") / "graph.whalebp";
    REQUIRE(save_graph(path, graph, &error));
    Graph from_disk;
    REQUIRE(load_graph(path, from_disk, &error));
    CHECK(graph_to_json(from_disk) == moved);
    std::filesystem::remove(path);
}

TEST_CASE(blueprint_event_tick_branch_variable_and_native_calls) {
    DemoRun run = run_demo_ticks(4);
    CHECK(run.open == 3);
    CHECK(run.closed == 1);
    REQUIRE(run.variables.size() == 2);
    CHECK(run.variables[0].type == ValueType::Int);
    CHECK(run.variables[0].as_int() == 0);
    CHECK(run.variables[1].as_bool());

    // Determinism: the same graph, natives and inputs produce the same values
    // and instruction count.
    const DemoRun again = run_demo_ticks(4);
    CHECK(again.instructions == run.instructions);
    CHECK(again.open == run.open);
    CHECK(again.closed == run.closed);
    REQUIRE(again.variables.size() == run.variables.size());
    for (usize index = 0; index < run.variables.size(); ++index) {
        CHECK(again.variables[index].type == run.variables[index].type);
        CHECK(again.variables[index].data.i == run.variables[index].data.i);
    }
}

TEST_CASE(blueprint_event_dispatch_kinds_and_custom_event) {
    Graph graph;
    graph.kind = GraphKind::Event;
    graph.name = "BP_Events";
    graph.id = graph.allocate_guid();
    int hits = 0;
    Runtime runtime;
    runtime.natives().add("event.hit", {}, ValueType::None, false,
                          [&hits](const Value*, u32) {
                              ++hits;
                              return Value::none();
                          });
    auto add_hit_chain = [&graph](EventKind kind, const char* name, f32 x, f32 y) {
        Node& event = add_event_node(graph, kind, name, x, y);
        Node& call = add_call(graph, "event.hit", {}, PinType::Exec, false, x + 240.0f, y);
        (void)graph.connect(node_pin(event, "then", PinDirection::Output)->id,
                      node_pin(call, "exec", PinDirection::Input)->id);
    };
    add_hit_chain(EventKind::Interact, "Interact", 30.0f, 40.0f);
    add_hit_chain(EventKind::TriggerEnter, "TriggerEnter", 30.0f, 140.0f);
    add_hit_chain(EventKind::TriggerExit, "TriggerExit", 30.0f, 240.0f);
    add_hit_chain(EventKind::Timer, "Timer", 30.0f, 340.0f);
    add_hit_chain(EventKind::Custom, "OnUsed", 30.0f, 440.0f);

    CHECK(!has_errors(validate_graph(graph)));
    const u64 asset = runtime.add_asset("BP_Events", graph);
    REQUIRE(runtime.find_asset(asset) != nullptr);
    REQUIRE(runtime.find_asset(asset)->program != nullptr);
    const InstanceId instance = runtime.spawn(asset);
    REQUIRE(instance != 0);

    const Value other = Value::integer(42);
    CHECK(runtime.dispatch(EventKind::Interact, &other, 1).completed == 1);
    CHECK(runtime.dispatch(EventKind::TriggerEnter, &other, 1).completed == 1);
    CHECK(runtime.dispatch(EventKind::TriggerExit, &other, 1).completed == 1);
    const Value elapsed = Value::real(0.5);
    CHECK(runtime.dispatch(EventKind::Timer, &elapsed, 1).completed == 1);
    CHECK(runtime.dispatch_custom("OnUsed").completed == 1);
    CHECK(hits == 5);

    // A custom name with no node does not enter an instance.
    CHECK(runtime.dispatch_custom("Missing").instances == 0);
}

TEST_CASE(blueprint_function_graph_call_returns_value) {
    Runtime runtime;
    const u64 asset = runtime.add_asset("F_AddOne", build_function_graph());
    const BlueprintAsset* compiled = runtime.find_asset(asset);
    REQUIRE(compiled != nullptr);
    REQUIRE(compiled->program != nullptr);
    CHECK(compiled->program->kind == GraphKind::Function);
    REQUIRE(compiled->program->chunks.size() == 1);
    CHECK(compiled->program->chunks[0].parameter_count == 1);
    const InstanceId instance = runtime.spawn(asset);
    REQUIRE(instance != 0);

    Value result = Value::none();
    const Value argument = Value::integer(3);
    std::string error;
    REQUIRE(runtime.call_function(instance, &argument, 1, result, &error));
    CHECK(error.empty());
    CHECK(result.type == ValueType::Int);
    CHECK(result.as_int() == 4);

    const Value negative = Value::integer(-11);
    REQUIRE(runtime.call_function(instance, &negative, 1, result, &error));
    CHECK(result.as_int() == -10);

    // Calling the event entry as a function is rejected.
    const u64 demo_asset = runtime.add_asset("BP_Demo", build_demo_door_graph());
    DoorCounters counters;
    register_door_natives(runtime.natives(), &counters);
    const InstanceId demo = runtime.spawn(demo_asset);
    CHECK(!runtime.call_function(demo, nullptr, 0, result, &error));
    CHECK(!error.empty());
}

TEST_CASE(blueprint_debugger_breakpoint_step_continue_and_watch) {
    Graph graph = build_demo_door_graph();
    Node* gold_set = find_node(graph, NodeKind::VariableSet, 900.0f);
    REQUIRE(gold_set != nullptr);
    const Guid breakpoint_node = gold_set->id;
    // The decrement is reached from the door.open call in the branch's true path.
    const Guid tick_call_node = find_node(graph, NodeKind::Call, 600.0f)->id;

    Runtime runtime;
    DoorCounters counters;
    register_door_natives(runtime.natives(), &counters);
    Debugger debugger;
    runtime.set_debugger(&debugger);
    const u64 asset = runtime.add_asset("BP_Demo", graph);
    const InstanceId instance = runtime.spawn(asset);
    (void)runtime.begin_play();

    debugger.add_watch("Gold");
    debugger.set_node_breakpoint(breakpoint_node, true);
    const RunReport paused = runtime.tick(1.0f / 60.0f);
    CHECK(paused.paused);
    CHECK(debugger.paused());
    const DebuggerState& state = debugger.state();
    CHECK(state.instance == instance);
    CHECK(state.node == breakpoint_node);
    CHECK(state.previous_node == tick_call_node);
    CHECK(state.entry_name == "tick");
    REQUIRE(state.variables.size() == 2);
    CHECK(state.variables[0].name == "Gold");
    CHECK(state.variables[0].value == "3");
    REQUIRE(state.watches.size() == 1);
    CHECK(state.watches[0].found);
    CHECK(state.watches[0].value == "3");
    const u32 instructions_at_break = state.instructions;

    // Stepping executes exactly one instruction and stops at the next.
    const RunReport stepped = runtime.resume_paused(true);
    CHECK(stepped.paused);
    CHECK(debugger.state().instructions > instructions_at_break);
    CHECK(debugger.state().node != Guid{0});

    // Continue leaves the node breakpoint and completes the tick.
    const RunReport finished = runtime.resume_paused(false);
    CHECK(!finished.paused);
    CHECK(finished.completed == 1);
    CHECK(!debugger.paused());
    const BlueprintInstance* found = runtime.find_instance(instance);
    REQUIRE(found != nullptr);
    CHECK(found->vm.variable_value(0)->as_int() == 2);

    // Instruction breakpoint: stop at the exact program counter even with the
    // node breakpoint cleared.
    debugger.clear_breakpoints();
    const BlueprintAsset* blueprint = runtime.find_asset(asset);
    REQUIRE(blueprint != nullptr);
    REQUIRE(blueprint->program != nullptr);
    const Node* branch = find_node(graph, NodeKind::Branch);
    REQUIRE(branch != nullptr);
    u32 branch_index = 0;
    for (usize index = 0; index < graph.nodes.size(); ++index) {
        if (graph.nodes[index].id == branch->id) {
            branch_index = static_cast<u32>(index);
        }
    }
    u32 branch_pc = 0;
    bool found_pc = false;
    for (usize pc = 0; pc < blueprint->program->code_nodes.size(); ++pc) {
        if (blueprint->program->code_nodes[pc] == branch_index) {
            branch_pc = static_cast<u32>(pc);
            found_pc = true;
            break;
        }
    }
    REQUIRE(found_pc);
    // Chunks partition the flat code array; the breakpoint key includes the chunk
    // index, so look up the event chunk that owns the branch instruction.
    u32 branch_chunk = 0;
    for (usize chunk = 0; chunk < blueprint->program->chunks.size(); ++chunk) {
        const Chunk& candidate = blueprint->program->chunks[chunk];
        if (branch_pc >= candidate.begin && branch_pc < candidate.end) {
            branch_chunk = static_cast<u32>(chunk);
            break;
        }
    }
    debugger.set_instruction_breakpoint(branch_chunk, branch_pc, true);
    const RunReport instruction_pause = runtime.tick(1.0f / 60.0f);
    CHECK(instruction_pause.paused);
    CHECK(debugger.state().pc == branch_pc);
    CHECK(debugger.state().node == branch->id);
    (void)runtime.resume_paused(false);
}

TEST_CASE(blueprint_debugger_pause_all) {
    Runtime runtime;
    DoorCounters counters;
    register_door_natives(runtime.natives(), &counters);
    Debugger debugger;
    runtime.set_debugger(&debugger);
    const u64 asset = runtime.add_asset("BP_Demo", build_demo_door_graph());
    (void)runtime.spawn(asset);
    (void)runtime.begin_play();

    debugger.pause_all();
    const RunReport pause = runtime.tick(1.0f / 60.0f);
    CHECK(pause.paused);
    CHECK(debugger.state().status == "pause all");
    const RunReport resumed = runtime.resume_paused(false);
    CHECK(!resumed.paused);
    CHECK(resumed.completed == 1);
}

TEST_CASE(blueprint_hot_reload_preserves_matching_variables) {
    Runtime runtime;
    DoorCounters counters;
    register_door_natives(runtime.natives(), &counters);
    Graph graph = build_demo_door_graph();
    const u64 asset = runtime.add_asset("BP_Demo", graph);
    const InstanceId instance = runtime.spawn(asset);
    (void)runtime.begin_play();
    BlueprintInstance* found = runtime.find_instance(instance);
    REQUIRE(found != nullptr);
    CHECK(found->vm.variable_value(0)->as_int() == 3);
    found->vm.set_variable_value(0, Value::integer(7));
    const u64 old_hash = runtime.find_asset(asset)->hash;

    // New program: Gold's default changes, a new variable appears. The live
    // value of Gold (7) must survive; Score starts at its default.
    Graph changed = graph;
    changed.variables[0].default_value = Literal::of_int(99);
    add_variable(changed, "Score", ValueType::Int, Literal::of_int(0));
    const ReloadReport reload = runtime.reload_asset(asset, changed);
    CHECK(reload.ok);
    CHECK(reload.new_hash != old_hash);
    CHECK(reload.preserved_values >= 2);
    CHECK(reload.reset_values == 1);
    CHECK(!reload.warnings.empty());
    found = runtime.find_instance(instance);
    REQUIRE(found != nullptr);
    CHECK(found->vm.variable_value(0)->as_int() == 7);
    CHECK(found->vm.variable_value(2)->as_int() == 0);
    CHECK(runtime.find_asset(asset)->generation == 2);

    // A second asset with the same graph uses the cached program.
    const usize cache_size = runtime.program_cache_size();
    const u64 second = runtime.add_asset("BP_Demo_Copy", changed);
    CHECK(runtime.program_cache_size() == cache_size);
    CHECK(runtime.find_asset(second)->program == runtime.find_asset(asset)->program);

    // A broken graph keeps the last good program and live values.
    Graph broken = changed;
    Node& begin = add_event_node(broken, EventKind::BeginPlay, "BeginPlayBroken", 30.0f, 40.0f);
    Node& call = add_call(broken, "missing.native", {}, PinType::Exec, false, 300.0f, 40.0f);
    (void)broken.connect(node_pin(begin, "then", PinDirection::Output)->id,
                   node_pin(call, "exec", PinDirection::Input)->id);
    const ReloadReport failed = runtime.reload_asset(asset, broken);
    CHECK(!failed.ok);
    CHECK(!failed.diagnostics.empty());
    CHECK(runtime.find_asset(asset)->hash == reload.new_hash);
    found = runtime.find_instance(instance);
    REQUIRE(found != nullptr);
    CHECK(found->vm.variable_value(0)->as_int() == 7);
}

TEST_CASE(blueprint_vm_refuses_a_program_with_out_of_range_registers) {
    // reg() indexes the register file without a check, and the register file is sized from
    // Program::max_registers. A program that names a register past that limit would write
    // outside the file, so bind() now refuses it and logs instead of running it.
    const auto make_program = []() {
        auto program = std::make_shared<Program>();
        program->kind = GraphKind::Event;
        program->name = "bad_registers";
        program->max_registers = 2;
        program->node_guids.push_back(1);
        Chunk chunk;
        chunk.is_event = true;
        chunk.event_kind = EventKind::BeginPlay;
        chunk.begin = 0;
        chunk.end = 2;
        chunk.max_registers = 2;
        program->chunks.push_back(chunk);
        program->constants.push_back(Value::integer(7));
        Instruction load;
        load.opcode = Op::LoadConst;
        load.dst = 200;
        load.imm = 0;
        program->code.push_back(load);
        Instruction end;
        end.opcode = Op::End;
        program->code.push_back(end);
        program->code_nodes.assign(program->code.size(), 0);
        return program;
    };

    auto broken = make_program();
    VM vm(1);
    vm.bind(broken, nullptr);
    CHECK(vm.program() == nullptr);
    const VmSummary refused = vm.run({}, 100);
    CHECK(refused.result == VmResult::NoEntry);

    auto valid = make_program();
    valid->code.front().dst = 1;
    vm.bind(valid, nullptr);
    REQUIRE(vm.program() != nullptr);
    REQUIRE(vm.begin_event(EventKind::BeginPlay, "", nullptr, 0));
    const VmSummary summary = vm.run({}, 100);
    CHECK(summary.result == VmResult::Completed);
}

TEST_CASE(blueprint_vm_watchdog_stops_a_runaway_program) {
    auto program = std::make_shared<Program>();
    program->kind = GraphKind::Event;
    program->name = "runaway";
    program->max_registers = 1;
    program->node_guids.push_back(1);
    Chunk chunk;
    chunk.is_event = true;
    chunk.event_kind = EventKind::Tick;
    chunk.begin = 0;
    chunk.end = 1;
    chunk.max_registers = 1;
    chunk.parameter_count = 1;
    chunk.parameter_types = {ValueType::Float};
    program->chunks.push_back(chunk);
    Instruction jump;
    jump.opcode = Op::Jump;
    jump.imm = 0;
    program->code.push_back(jump);
    program->code_nodes.push_back(0);

    NativeLibrary natives;
    VM vm(7);
    vm.bind(program, &natives);
    const Value delta = Value::real(1.0 / 60.0);
    REQUIRE(vm.begin_event(EventKind::Tick, "", &delta, 1));
    const VmSummary summary = vm.run({}, 100);
    CHECK(summary.result == VmResult::BudgetExceeded);
    CHECK(summary.instructions == 101);
    CHECK(summary.error.find("budget") != std::string::npos);
    CHECK(vm.frame_count() == 0);
    CHECK(!vm.paused());
}

TEST_CASE(blueprint_validation_and_compile_diagnostics) {
    // Manually inserted link with mismatched types.
    Graph graph = build_demo_door_graph();
    const Node* literal_false = nullptr;
    const Pin* bool_value = nullptr;
    const Pin* int_input = nullptr;
    for (const Node& node : graph.nodes) {
        if (node.kind == NodeKind::Literal && node.literal.type == ValueType::Bool) {
            literal_false = &node;
            bool_value = node_pin(node, "value", PinDirection::Output);
        }
        if (node.kind == NodeKind::VariableSet && int_input == nullptr &&
            node.name == "Set Gold") {
            int_input = node_pin(node, "value", PinDirection::Input);
        }
    }
    REQUIRE(literal_false != nullptr);
    REQUIRE(bool_value != nullptr);
    REQUIRE(int_input != nullptr);
    Link bad;
    bad.id = graph.allocate_guid();
    bad.from_pin = bool_value->id;
    bad.to_pin = int_input->id;
    graph.links.push_back(bad);
    CHECK(has_errors(validate_graph(graph)));

    // Exec cycle between two branch nodes.
    Graph cycle;
    cycle.kind = GraphKind::Event;
    cycle.name = "cycle";
    add_event_node(cycle, EventKind::BeginPlay, "BeginPlay", 0.0f, 0.0f);
    Node& first = add_branch(cycle, 200.0f, 0.0f);
    Node& second = add_branch(cycle, 400.0f, 0.0f);
    CHECK(cycle.connect(node_pin(first, "true", PinDirection::Output)->id,
                        node_pin(second, "exec", PinDirection::Input)->id));
    CHECK(cycle.connect(node_pin(second, "true", PinDirection::Output)->id,
                        node_pin(first, "exec", PinDirection::Input)->id));
    bool cycle_reported = false;
    for (const Diagnostic& diagnostic : validate_graph(cycle)) {
        if (diagnostic.severity == DiagnosticSeverity::Error &&
            diagnostic.message.find("cycle") != std::string::npos) {
            cycle_reported = true;
        }
    }
    CHECK(cycle_reported);

    // Unknown native function is a compile error, not a validation error.
    Graph call_graph;
    call_graph.kind = GraphKind::Event;
    call_graph.name = "missing call";
    Node& event = add_event_node(call_graph, EventKind::BeginPlay, "BeginPlay", 0.0f, 0.0f);
    Node& call = add_call(call_graph, "does.not.exist", {}, PinType::Exec, false, 250.0f, 0.0f);
    (void)call_graph.connect(node_pin(event, "then", PinDirection::Output)->id,
                       node_pin(call, "exec", PinDirection::Input)->id);
    NativeLibrary natives;
    const CompileResult compiled = compile_graph(call_graph, natives);
    CHECK(!compiled.ok);
    CHECK(has_errors(compiled.diagnostics));

    // Future format versions are rejected instead of being half-read.
    Graph ignored;
    std::string error;
    CHECK(!graph_from_json("{\"format\": 99}", ignored, &error));
    CHECK(error.find("version") != std::string::npos);
}

// Compile readiness.
// read-only compile state. Whale compiles
// synchronously, so Compiling is never observed.
TEST_CASE(blueprint_compile_readiness_successful_compile_is_up_to_date) {
    Runtime runtime;
    DoorCounters counters;
    register_door_natives(runtime.natives(), &counters);
    runtime.set_compile_readiness_enabled(true);
    CHECK(runtime.compile_readiness_enabled());

    Graph graph = build_demo_door_graph();
    const u64 asset = runtime.add_asset("BP_Ready", graph);
    REQUIRE(runtime.find_asset(asset) != nullptr);
    const u32 generation = runtime.find_asset(asset)->generation;
    const Program* program = runtime.find_asset(asset)->program.get();
    REQUIRE(program != nullptr);
    const u64 reloads = runtime.reload_count();

    const ReloadReport reload = runtime.reload_asset(asset, graph);
    CHECK(reload.ok);
    CHECK(runtime.compile_state(asset) == CompileReadiness::UpToDate);
    const CompileReadinessSummary summary = runtime.compile_state_summary();
    CHECK(summary.worst == CompileReadiness::UpToDate);
    CHECK(summary.counts.up_to_date == 1);
    CHECK(summary.counts.stale == 0);
    CHECK(summary.counts.failed == 0);
    CHECK(summary.counts.excluded == 0);
    CHECK(runtime.find_asset(asset)->generation == generation + 1);
    CHECK(runtime.find_asset(asset)->program.get() == program);
    CHECK(runtime.reload_count() == reloads + 1);
}

TEST_CASE(blueprint_compile_readiness_edit_without_compile_is_stale) {
    Runtime runtime;
    DoorCounters counters;
    register_door_natives(runtime.natives(), &counters);
    runtime.set_compile_readiness_enabled(true);
    Graph graph = build_demo_door_graph();
    const u64 asset = runtime.add_asset("BP_Stale", graph);
    const InstanceId instance = runtime.spawn(asset);
    REQUIRE(instance != 0);
    (void)runtime.begin_play();
    BlueprintInstance* found = runtime.find_instance(instance);
    REQUIRE(found != nullptr);
    const std::vector<Value> values_before = found->vm.variable_values();
    const Program* program = runtime.find_asset(asset)->program.get();
    const u32 generation = runtime.find_asset(asset)->generation;
    const u64 reloads = runtime.reload_count();
    const u64 binds = runtime.bind_count();

    Graph edited = graph;
    edited.variables[0].default_value = Literal::of_int(17);
    runtime.note_authored_graph(asset, edited);

    CHECK(runtime.compile_state(asset) == CompileReadiness::Stale);
    // Host path: the editor passes its own authoring hash without compiling.
    CHECK(runtime.compile_state(asset, hash_graph(edited)) == CompileReadiness::Stale);
    const CompileReadinessSummary summary = runtime.compile_state_summary();
    CHECK(summary.worst == CompileReadiness::Stale);
    CHECK(summary.counts.up_to_date == 0);
    CHECK(summary.counts.stale == 1);
    CHECK(summary.counts.failed == 0);
    CHECK(summary.counts.excluded == 0);
    CHECK(runtime.find_asset(asset)->program.get() == program);
    CHECK(runtime.find_asset(asset)->generation == generation);
    CHECK(runtime.reload_count() == reloads);
    CHECK(runtime.bind_count() == binds);
    CHECK(runtime.bind_count() == 0);
    found = runtime.find_instance(instance);
    REQUIRE(found != nullptr);
    const std::vector<Value> values_after = found->vm.variable_values();
    REQUIRE(values_after.size() == values_before.size());
    for (usize index = 0; index < values_before.size(); ++index) {
        CHECK(values_after[index].type == values_before[index].type);
        CHECK(values_after[index].data.i == values_before[index].data.i);
    }

    // A successful reload clears the edit, after which an in-place graph change
    // is detected as Stale by the single-argument query too.
    CHECK(runtime.reload_asset(asset, graph).ok);
    CHECK(runtime.compile_state(asset) == CompileReadiness::UpToDate);
    runtime.find_asset(asset)->graph.variables[0].default_value = Literal::of_int(23);
    CHECK(runtime.compile_state(asset) == CompileReadiness::Stale);
}

TEST_CASE(blueprint_compile_readiness_failed_compile_is_failed) {
    Runtime runtime;
    DoorCounters counters;
    register_door_natives(runtime.natives(), &counters);
    runtime.set_compile_readiness_enabled(true);
    Graph graph = build_demo_door_graph();
    const u64 asset = runtime.add_asset("BP_Fail", graph);
    const InstanceId instance = runtime.spawn(asset);
    REQUIRE(instance != 0);
    (void)runtime.begin_play();
    const Program* program = runtime.find_asset(asset)->program.get();
    REQUIRE(program != nullptr);
    const u64 old_hash = runtime.find_asset(asset)->hash;

    Graph broken = graph;
    Node& begin = add_event_node(broken, EventKind::BeginPlay, "BeginPlayBroken", 30.0f, 40.0f);
    Node& call = add_call(broken, "missing.native", {}, PinType::Exec, false, 300.0f, 40.0f);
    (void)broken.connect(node_pin(begin, "then", PinDirection::Output)->id,
                         node_pin(call, "exec", PinDirection::Input)->id);

    const ReloadReport failed = runtime.reload_asset(asset, broken);
    CHECK(!failed.ok);
    CHECK(!failed.diagnostics.empty());
    CHECK(failed.new_hash != old_hash); // Authored (rejected) hash != compiled hash.
    CompileReadinessState details{};
    REQUIRE(runtime.compile_readiness_state(asset, details));
    CHECK(!details.last_compile_ok);
    CHECK(details.has_program);
    CHECK(details.compiled_hash == old_hash);
    CHECK(details.authored_hash == details.compiled_hash); // Rejected edit not accepted.
    CHECK(runtime.compile_state(asset) == CompileReadiness::Failed);
    CHECK(runtime.find_asset(asset)->program.get() == program);
    CHECK(runtime.find_asset(asset)->hash == old_hash);
    BlueprintInstance* found = runtime.find_instance(instance);
    REQUIRE(found != nullptr);
    CHECK(found->vm.variable_value(0)->as_int() == 3);
}

TEST_CASE(blueprint_compile_readiness_queries_do_not_recompile) {
    Runtime runtime;
    DoorCounters counters;
    register_door_natives(runtime.natives(), &counters);
    runtime.set_compile_readiness_enabled(true);
    Graph graph = build_demo_door_graph();
    const u64 asset = runtime.add_asset("BP_ReadOnly", graph);
    const InstanceId instance = runtime.spawn(asset);
    REQUIRE(instance != 0);
    (void)runtime.begin_play();
    BlueprintInstance* found = runtime.find_instance(instance);
    REQUIRE(found != nullptr);
    found->vm.set_variable_value(0, Value::integer(7));

    const u32 generation = runtime.find_asset(asset)->generation;
    const usize cache_size = runtime.program_cache_size();
    const Program* program = runtime.find_asset(asset)->program.get();
    const u64 reloads = runtime.reload_count();
    const u64 binds = runtime.bind_count();
    const usize diagnostics = runtime.find_asset(asset)->diagnostics.size();
    const std::string first_diagnostic = diagnostics > 0
                                             ? runtime.find_asset(asset)->diagnostics[0].message
                                             : std::string{};
    const std::vector<Value> values_before = found->vm.variable_values();

    for (u32 index = 0; index < 5; ++index) {
        CHECK(runtime.compile_state(asset) == CompileReadiness::UpToDate);
        (void)runtime.compile_state_summary();
        CompileReadinessState details{};
        CHECK(runtime.compile_readiness_state(asset, details));
    }
    CHECK(runtime.find_asset(asset)->generation == generation);
    CHECK(runtime.program_cache_size() == cache_size);
    CHECK(runtime.find_asset(asset)->program.get() == program);
    CHECK(runtime.reload_count() == reloads);
    CHECK(runtime.bind_count() == binds);
    CHECK(runtime.find_asset(asset)->diagnostics.size() == diagnostics);
    if (diagnostics > 0) {
        CHECK(runtime.find_asset(asset)->diagnostics[0].message == first_diagnostic);
    }
    found = runtime.find_instance(instance);
    REQUIRE(found != nullptr);
    const std::vector<Value> values_after = found->vm.variable_values();
    REQUIRE(values_after.size() == values_before.size());
    for (usize index = 0; index < values_before.size(); ++index) {
        CHECK(values_after[index].data.i == values_before[index].data.i);
    }
}

TEST_CASE(blueprint_compile_readiness_fixed_source_reload_is_up_to_date) {
    Runtime runtime;
    DoorCounters counters;
    register_door_natives(runtime.natives(), &counters);
    runtime.set_compile_readiness_enabled(true);
    Graph graph = build_demo_door_graph();
    const u64 asset = runtime.add_asset("BP_Fix", graph);
    const InstanceId instance = runtime.spawn(asset);
    REQUIRE(instance != 0);
    (void)runtime.begin_play();
    BlueprintInstance* found = runtime.find_instance(instance);
    REQUIRE(found != nullptr);
    found->vm.set_variable_value(0, Value::integer(7));

    Graph broken = graph;
    Node& begin = add_event_node(broken, EventKind::BeginPlay, "BeginPlayBroken", 30.0f, 40.0f);
    Node& call = add_call(broken, "missing.native", {}, PinType::Exec, false, 300.0f, 40.0f);
    (void)broken.connect(node_pin(begin, "then", PinDirection::Output)->id,
                         node_pin(call, "exec", PinDirection::Input)->id);
    CHECK(!runtime.reload_asset(asset, broken).ok);
    CHECK(runtime.compile_state(asset) == CompileReadiness::Failed);

    Graph fixed = graph;
    fixed.variables[0].default_value = Literal::of_int(99);
    add_variable(fixed, "Score", ValueType::Int, Literal::of_int(0));
    const u32 generation = runtime.find_asset(asset)->generation;
    const ReloadReport reload = runtime.reload_asset(asset, fixed);
    CHECK(reload.ok);
    CHECK(reload.preserved_values >= 2);
    CHECK(reload.reset_values == 1);
    CHECK(runtime.compile_state(asset) == CompileReadiness::UpToDate);
    CHECK(runtime.compile_state_summary().counts.up_to_date == 1);
    CHECK(runtime.find_asset(asset)->generation == generation + 1);
    found = runtime.find_instance(instance);
    REQUIRE(found != nullptr);
    CHECK(found->vm.variable_value(0)->as_int() == 7);
    CHECK(found->vm.variable_value(2)->as_int() == 0);
}

TEST_CASE(blueprint_compile_readiness_cached_reload_up_to_date_without_diagnostics) {
    Runtime runtime;
    DoorCounters counters;
    register_door_natives(runtime.natives(), &counters);
    runtime.set_compile_readiness_enabled(true);
    Graph graph = build_demo_door_graph();
    const u64 asset = runtime.add_asset("BP_Cached", graph);

    Graph edited = graph;
    edited.variables[0].default_value = Literal::of_int(21);
    CHECK(runtime.reload_asset(asset, edited).ok);
    const u32 generation = runtime.find_asset(asset)->generation;

    Graph broken = edited;
    Node& begin = add_event_node(broken, EventKind::BeginPlay, "BeginPlayBroken", 30.0f, 40.0f);
    Node& call = add_call(broken, "missing.native", {}, PinType::Exec, false, 300.0f, 40.0f);
    (void)broken.connect(node_pin(begin, "then", PinDirection::Output)->id,
                         node_pin(call, "exec", PinDirection::Input)->id);
    const ReloadReport failed = runtime.reload_asset(asset, broken);
    CHECK(!failed.ok);
    CHECK(runtime.compile_state(asset) == CompileReadiness::Failed);

    const ReloadReport cached = runtime.reload_asset(asset, edited);
    CHECK(cached.ok);
    CHECK(cached.from_cache);
    CHECK(cached.diagnostics.empty());
    CHECK(runtime.compile_state(asset) == CompileReadiness::UpToDate);
    CHECK(runtime.find_asset(asset)->diagnostics.empty());
    CHECK(runtime.find_asset(asset)->generation == generation + 1);

    // A forced (non-cached) reload of the broken source restores diagnostics
    // and latches the failure again.
    runtime.clear_program_cache();
    const ReloadReport forced = runtime.reload_asset(asset, broken);
    CHECK(!forced.ok);
    CHECK(!forced.diagnostics.empty());
    CHECK(runtime.compile_state(asset) == CompileReadiness::Failed);
}

TEST_CASE(blueprint_compile_readiness_aggregate_and_excluded_assets) {
    Runtime runtime;
    DoorCounters counters;
    register_door_natives(runtime.natives(), &counters);
    runtime.set_compile_readiness_enabled(true);
    Graph graph = build_demo_door_graph();

    // Asset A: edited after a good compile -> Stale.
    const u64 stale_asset = runtime.add_asset("BP_Stale_A", graph);
    Graph edited = graph;
    edited.variables[0].default_value = Literal::of_int(31);
    runtime.note_authored_graph(stale_asset, edited);
    CHECK(runtime.compile_state(stale_asset) == CompileReadiness::Stale);

    // Asset B: a latched compile failure -> Failed.
    const u64 failed_asset = runtime.add_asset("BP_Failed_B", graph);
    Graph broken = graph;
    Node& begin = add_event_node(broken, EventKind::BeginPlay, "BeginPlayBroken", 30.0f, 40.0f);
    Node& call = add_call(broken, "missing.native", {}, PinType::Exec, false, 300.0f, 40.0f);
    (void)broken.connect(node_pin(begin, "then", PinDirection::Output)->id,
                         node_pin(call, "exec", PinDirection::Input)->id);
    CHECK(!runtime.reload_asset(failed_asset, broken).ok);
    CHECK(runtime.compile_state(failed_asset) == CompileReadiness::Failed);

    const CompileReadinessSummary summary = runtime.compile_state_summary();
    CHECK(summary.counts.up_to_date == 0);
    CHECK(summary.counts.stale == 1);
    CHECK(summary.counts.failed == 1);
    CHECK(summary.counts.excluded == 0);
    // Worst-of ranking follows the contract: Stale outranks Failed.
    CHECK(summary.worst == CompileReadiness::Stale);

    // An asset that never produced a program is Excluded and is counted as such.
    Graph invalid = graph;
    Node& bad_begin = add_event_node(invalid, EventKind::BeginPlay, "BeginPlayBad", 30.0f, 40.0f);
    Node& bad_call = add_call(invalid, "still.missing", {}, PinType::Exec, false, 300.0f, 40.0f);
    (void)invalid.connect(node_pin(bad_begin, "then", PinDirection::Output)->id,
                          node_pin(bad_call, "exec", PinDirection::Input)->id);
    const u64 excluded_asset = runtime.add_asset("BP_NoProgram", invalid);
    REQUIRE(runtime.find_asset(excluded_asset) != nullptr);
    CHECK(runtime.find_asset(excluded_asset)->program == nullptr);
    CHECK(runtime.compile_state(excluded_asset) == CompileReadiness::Excluded);
    const CompileReadinessSummary with_excluded = runtime.compile_state_summary();
    CHECK(with_excluded.counts.excluded == 1);
    CHECK(with_excluded.worst == CompileReadiness::Stale);
}

TEST_CASE(blueprint_compile_readiness_opt_in_off_is_no_op) {
    Runtime runtime;
    DoorCounters counters;
    register_door_natives(runtime.natives(), &counters);
    CHECK(!runtime.compile_readiness_enabled());

    Graph graph = build_demo_door_graph();
    const u64 asset = runtime.add_asset("BP_Legacy", graph);
    const InstanceId instance = runtime.spawn(asset);
    REQUIRE(instance != 0);
    (void)runtime.begin_play();
    BlueprintInstance* found = runtime.find_instance(instance);
    REQUIRE(found != nullptr);
    found->vm.set_variable_value(0, Value::integer(7));

    Graph changed = graph;
    changed.variables[0].default_value = Literal::of_int(99);
    add_variable(changed, "Score", ValueType::Int, Literal::of_int(0));
    const ReloadReport reload = runtime.reload_asset(asset, changed);
    CHECK(reload.ok);
    CHECK(reload.preserved_values >= 2);
    CHECK(reload.reset_values == 1);
    CHECK(runtime.find_asset(asset)->generation == 2);

    // Existing last-good-program behaviour is unchanged while off.
    Graph broken = changed;
    Node& begin = add_event_node(broken, EventKind::BeginPlay, "BeginPlayBroken", 30.0f, 40.0f);
    Node& call = add_call(broken, "missing.native", {}, PinType::Exec, false, 300.0f, 40.0f);
    (void)broken.connect(node_pin(begin, "then", PinDirection::Output)->id,
                         node_pin(call, "exec", PinDirection::Input)->id);
    const ReloadReport failed = runtime.reload_asset(asset, broken);
    CHECK(!failed.ok);
    CHECK(!failed.diagnostics.empty());
    CHECK(runtime.find_asset(asset)->hash == reload.new_hash);
    found = runtime.find_instance(instance);
    REQUIRE(found != nullptr);
    CHECK(found->vm.variable_value(0)->as_int() == 7);

    // Every new query is a no-op while off, including the edit note.
    runtime.note_authored_graph(asset, broken);
    CHECK(runtime.compile_state(asset) == CompileReadiness::Excluded);
    CHECK(runtime.compile_state(asset, hash_graph(changed)) == CompileReadiness::Excluded);
    CHECK(runtime.compile_state_summary().worst == CompileReadiness::Excluded);
    const CompileReadinessSummary summary = runtime.compile_state_summary();
    CHECK(summary.counts.up_to_date == 0);
    CHECK(summary.counts.stale == 0);
    CHECK(summary.counts.failed == 0);
    CHECK(summary.counts.excluded == 0);
    CompileReadinessState details{};
    CHECK(!runtime.compile_readiness_state(asset, details));

    // Enabling after the fact does not synthesise rows: reload while enabled
    // starts recording from that point onwards.
    runtime.set_compile_readiness_enabled(true);
    CHECK(runtime.compile_state(asset) == CompileReadiness::Excluded);
    CHECK(runtime.reload_asset(asset, changed).ok);
    CHECK(runtime.compile_state(asset) == CompileReadiness::UpToDate);
}
