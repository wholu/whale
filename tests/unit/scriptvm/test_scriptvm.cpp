#include "whale/scriptvm/Bytecode.h"
#include "whale/scriptvm/Compiler.h"
#include "whale/scriptvm/Host.h"
#include "whale/scriptvm/HotReload.h"
#include "whale/scriptvm/Lexer.h"
#include "whale/scriptvm/VM.h"
#include "test_framework.h"
#include "test_paths.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace whale;
using namespace whale::scriptvm;

namespace {

void make_hosts(HostRegistry& hosts) {
    register_demo_hosts(hosts);
}

std::shared_ptr<const Program> compile_ok(const std::string& source, const HostRegistry& hosts) {
    CompileResult result = compile_source(source, hosts);
    CHECK(result.ok());
    return result.program;
}

RunResult run_program(const std::shared_ptr<const Program>& program, const HostRegistry& hosts,
                      std::string_view entry = "main", std::span<const Value> arguments = {},
                      VmLimits limits = {}) {
    VM vm(program, hosts);
    return vm.run(entry, arguments, limits);
}

bool has_message(const std::vector<Diagnostic>& diagnostics, std::string_view text) {
    for (const Diagnostic& diagnostic : diagnostics) {
        if (diagnostic.message.find(text) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::string expression_source(Type type, const std::string& expression) {
    return "fn main() -> " + std::string(type_name(type)) + " { return " + expression + "; }";
}

RunResult run_expression(Type type, const std::string& expression, const HostRegistry& hosts,
                         VmLimits limits = {}) {
    const std::shared_ptr<const Program> program = compile_ok(expression_source(type, expression), hosts);
    if (program == nullptr) {
        return RunResult{};
    }
    return run_program(program, hosts, "main", {}, limits);
}

i32 eval_i32(const std::string& expression, const HostRegistry& hosts) {
    return run_expression(Type::I32, expression, hosts).value.as_i32();
}

bool eval_bool(const std::string& expression, const HostRegistry& hosts) {
    return run_expression(Type::Bool, expression, hosts).value.as_bool();
}

f32 eval_f32(const std::string& expression, const HostRegistry& hosts) {
    return run_expression(Type::F32, expression, hosts).value.as_f32();
}

void write_text_file(const std::filesystem::path& path, std::string_view text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
}

// Opt-in guard scaffolding. The rebuilding host is a plain function reading
// these fields rather than a capturing lambda: clear() destroys the very
// std::function that is executing, so the callback must not touch its closure
// afterwards.
struct RebuildScenario {
    HostRegistry* registry = nullptr;
    std::shared_ptr<const Program> program;
    Type rebound_return_type = Type::F32;
    bool write_stale_error = false;
    bool nested_while_unbound = false;
    int rebuilds = 0;
    int new_callback_calls = 0;
    int nested_clean_failures = 0;
    std::string nested_error;
};

RebuildScenario g_rebuild;

struct GuardToggle {
    explicit GuardToggle(bool enabled) : previous(host_rebuild_guard_enabled()) {
        set_host_rebuild_guard_enabled(enabled);
    }
    ~GuardToggle() { set_host_rebuild_guard_enabled(previous); }
    GuardToggle(const GuardToggle&) = delete;
    GuardToggle& operator=(const GuardToggle&) = delete;

    bool previous;
};

Value rebound_host_add(const HostCallContext&, std::span<const Value>, std::string&) {
    ++g_rebuild.new_callback_calls;
    return g_rebuild.rebound_return_type == Type::F32 ? Value::f32_value(7.0f) : Value::i32_value(7);
}

Value rebuilding_host_add(const HostCallContext&, std::span<const Value>, std::string& error) {
    if (g_rebuild.write_stale_error) {
        error = "host_add expects two i32 arguments";
    }
    HostRegistry* registry = g_rebuild.registry;
    registry->clear();
    ++g_rebuild.rebuilds;
    if (g_rebuild.nested_while_unbound) {
        const RunResult nested = run_program(g_rebuild.program, *registry);
        g_rebuild.nested_error = nested.error;
        if (nested.error.find("not registered") != std::string::npos) {
            ++g_rebuild.nested_clean_failures;
        }
    }
    (void)registry->add("host_add", {Type::I32, Type::I32}, g_rebuild.rebound_return_type,
                        rebound_host_add);
    return Value::i32_value(99);
}

void reset_rebuild_scenario(HostRegistry& hosts) {
    g_rebuild = RebuildScenario{};
    g_rebuild.registry = &hosts;
}

void install_rebuilding_host_add(HostRegistry& hosts) {
    hosts.clear();
    (void)hosts.add("host_add", {Type::I32, Type::I32}, Type::I32, rebuilding_host_add);
}

std::shared_ptr<const Program> compile_host_add(HostRegistry& hosts) {
    return compile_ok("fn main() -> i32 { return host_add(20, 22); }", hosts);
}

} // namespace

TEST_CASE(elan_precedence_and_associativity) {
    HostRegistry hosts;
    make_hosts(hosts);

    CHECK(eval_i32("2 + 3 * 4", hosts) == 14);
    CHECK(eval_i32("(2 + 3) * 4", hosts) == 20);
    CHECK(eval_i32("10 - 3 - 2", hosts) == 5);
    CHECK(eval_i32("100 / 5 / 2", hosts) == 10);
    CHECK(eval_i32("2 * 3 % 4", hosts) == 2);
    CHECK(eval_bool("1 + 2 < 4 && 4 == 4", hosts));
    CHECK(!eval_bool("false || true && false", hosts));
    CHECK(eval_bool("!false && true", hosts));
    CHECK(eval_bool("(1 < 2) == true", hosts));
    CHECK(eval_i32("-2 * -3", hosts) == 6);
}

TEST_CASE(elan_unary_and_binary_type_errors) {
    HostRegistry hosts;
    make_hosts(hosts);

    struct Case {
        const char* source;
        const char* message;
    };
    const Case cases[] = {
        {"fn main() -> i32 { return 1 + true; }", "requires numeric operands"},
        {"fn main() -> bool { return !1; }", "requires bool"},
        {"fn main() -> i32 { return -\"x\"; }", "requires i32 or f32"},
        {"fn main() -> f32 { return 1.0 % 2.0; }", "only defined for i32"},
        {"fn main() -> bool { return 1 && true; }", "requires bool operands"},
        {"fn main() -> bool { return true < false; }", "matching i32, f32 or string"},
        {"fn main() -> i32 { return 1 + 2.0; }", "matching types"},
    };
    for (const Case& test_case : cases) {
        const CompileResult result = compile_source(test_case.source, hosts);
        CHECK(!result.ok());
        CHECK(has_message(result.diagnostics, test_case.message));
    }

    CHECK(eval_f32("-(1.5 + 2.5)", hosts) == -4.0f);
    CHECK(eval_bool("!false", hosts));
}

TEST_CASE(elan_unknown_identifier_and_function) {
    HostRegistry hosts;
    make_hosts(hosts);

    CompileResult identifier = compile_source("fn main() -> i32 { let x: i32 = missing; return x; }", hosts);
    CHECK(!identifier.ok());
    CHECK(has_message(identifier.diagnostics, "unknown identifier 'missing'"));
    CHECK(!identifier.diagnostics.empty());
    CHECK(identifier.diagnostics[0].span.line == 1);

    CompileResult call = compile_source("fn main() -> i32 { return no_such_call(); }", hosts);
    CHECK(!call.ok());
    CHECK(has_message(call.diagnostics, "unknown function 'no_such_call'"));
}

TEST_CASE(elan_call_arity_and_types) {
    HostRegistry hosts;
    make_hosts(hosts);

    const std::string callee = "fn add(a: i32, b: f32) -> i32 { return a; }\n";

    CompileResult arity = compile_source(callee + "fn main() -> i32 { return add(1); }", hosts);
    CHECK(!arity.ok());
    CHECK(has_message(arity.diagnostics, "expects 2 argument(s), found 1"));

    CompileResult type = compile_source(callee + "fn main() -> i32 { return add(1, 2); }", hosts);
    CHECK(!type.ok());
    CHECK(has_message(type.diagnostics, "argument 2 expects f32, found i32"));

    CompileResult host_arity = compile_source("fn main() -> i32 { return host_add(1); }", hosts);
    CHECK(!host_arity.ok());
    CHECK(has_message(host_arity.diagnostics, "host function 'host_add' expects 2"));

    CompileResult host_type = compile_source("fn main() -> i32 { return host_add(1, true); }", hosts);
    CHECK(!host_type.ok());
    CHECK(has_message(host_type.diagnostics, "argument 2 expects i32, found bool"));

    CompileResult unknown_host = compile_source("fn main() -> i32 { return host_missing(1); }", hosts);
    CHECK(!unknown_host.ok());
    CHECK(has_message(unknown_host.diagnostics, "unknown function 'host_missing'"));
}

TEST_CASE(elan_if_while_and_return) {
    HostRegistry hosts;
    make_hosts(hosts);

    const char* source = R"(
fn fib(n: i32) -> i32 {
    if (n < 2) {
        return n;
    }
    return fib(n - 1) + fib(n - 2);
}

fn main() -> i32 {
    let sum: i32 = 0;
    let i: i32 = 0;
    while (i < 10) {
        if (i == 5) {
            sum = sum + 100;
        } else {
            sum = sum + i;
        }
        i = i + 1;
    }
    return sum + fib(7);
}
)";
    const std::shared_ptr<const Program> program = compile_ok(source, hosts);
    REQUIRE(program != nullptr);
    const RunResult result = run_program(program, hosts);
    REQUIRE(result.ok());
    CHECK(result.value.as_i32() == 153);
}

TEST_CASE(elan_if_without_else_keeps_the_stack_balanced) {
    HostRegistry hosts;
    make_hosts(hosts);

    const char* source = R"(
fn choose(flag: bool) -> i32 {
    let value: i32 = 7;
    if (flag) {
        value = value + 1;
    }
    return value;
}

fn main() -> i32 {
    return choose(true) * 10 + choose(false);
}
)";
    const std::shared_ptr<const Program> program = compile_ok(source, hosts);
    REQUIRE(program != nullptr);
    const RunResult result = run_program(program, hosts);
    REQUIRE(result.ok());
    CHECK(result.value.as_i32() == 87);
}

// Regression: an `else if` chain is linear in the source, so parsing, checking and emitting it
// must not use one C++ stack frame per link. Before this test the chain below overflowed the
// parser stack (~1500 links) and killed the process instead of compiling.
TEST_CASE(elan_long_else_if_chain_compiles_and_runs) {
    HostRegistry hosts;
    make_hosts(hosts);

    constexpr int kLinks = 2000;
    std::string source = "fn classify(x: i32) -> i32 {\n    let value: i32 = 0;\n    if (x == -1) {\n        value = 0;\n";
    for (int index = 0; index < kLinks; ++index) {
        source += "    } else if (x == " + std::to_string(index) + ") {\n        value = " +
                  std::to_string(index + 1) + ";\n";
    }
    source += "    } else {\n        value = -1;\n    }\n    return value;\n}\n";
    source += "fn main() -> i32 { return classify(1999) * 1000 + classify(0) + classify(5000); }\n";

    const std::shared_ptr<const Program> program = compile_ok(source, hosts);
    REQUIRE(program != nullptr);
    const RunResult result = run_program(program, hosts);
    REQUIRE(result.ok());
    // classify(1999) == 2000, classify(0) == 1, classify(5000) == -1.
    CHECK(result.value.as_i32() == 2000 * 1000 + 1 - 1);
}

// The chain cap is a diagnostic, never a crash.
TEST_CASE(elan_else_if_chain_over_the_cap_is_a_diagnostic) {
    HostRegistry hosts;
    make_hosts(hosts);

    std::string source = "fn main() -> i32 {\n    let x: i32 = 0;\n    if (x == 0) { x = 1; }";
    for (int index = 0; index < 5000; ++index) {
        source += " else if (x == 1) { x = 2; }";
    }
    source += "\n    return x;\n}\n";

    const CompileResult result = compile_source(source, hosts);
    CHECK(!result.ok());
    CHECK(result.program == nullptr);
    CHECK(has_message(result.diagnostics, "else-if chain is longer than"));
}

// Regression: `lex()` rejects sources above its size limit before tokenising anything. That
// early-out used to return no tokens at all, and the parser indexes tokens_[0] unconditionally,
// so an oversized source crashed the compiler instead of producing the diagnostic.
TEST_CASE(elan_oversized_source_is_rejected_without_crashing) {
    HostRegistry hosts;
    make_hosts(hosts);

    std::string source(4u * 1024u * 1024u + 16u, ' ');
    source += "fn main() -> i32 { return 1; }";

    const LexResult lexed = lex(source);
    CHECK(lexed.diagnostics.size() == 1);
    CHECK(!lexed.tokens.empty());
    CHECK(lexed.tokens.back().kind == TokenKind::End);

    const CompileResult result = compile_source(source, hosts);
    CHECK(!result.ok());
    CHECK(result.program == nullptr);
    CHECK(has_message(result.diagnostics, "source exceeds the 4 MiB limit"));
}

// Regression: an `if`/`else` whose branches all return, as the *last* statement of a function, used
// to leave its end-of-if jump pointing one past the final instruction (`code.size()`), which the
// verifier rejects - so valid functions in the style the language guide recommends failed to
// compile with an internal "jump target N is out of range" error. Covers the non-`unit`, the
// `unit` (both branches return explicitly) and the `else if` chain shapes.
TEST_CASE(elan_if_else_terminated_function_compiles) {
    HostRegistry hosts;
    make_hosts(hosts);

    const char* source = R"(
fn grade(x: i32) -> i32 {
    if (x < 0) {
        return -1;
    } else if (x == 0) {
        return 0;
    } else {
        return 1;
    }
}

fn report(x: i32) {
    if (x < 0) {
        return;
    } else {
        return;
    }
}

fn main() -> i32 {
    report(1);
    return grade(-5) * 100 + grade(0) * 10 + grade(5);
}
)";
    const std::shared_ptr<const Program> program = compile_ok(source, hosts);
    REQUIRE(program != nullptr);
    const RunResult result = run_program(program, hosts);
    REQUIRE(result.ok());
    // grade(-5) == -1, grade(0) == 0, grade(5) == 1.
    CHECK(result.value.as_i32() == -99);
}

TEST_CASE(elan_recursion_and_call_depth_limit) {
    HostRegistry hosts;
    make_hosts(hosts);

    const char* bounded = R"(
fn down(n: i32) -> i32 {
    if (n <= 0) {
        return 0;
    }
    return down(n - 1);
}
fn main() -> i32 { return down(20); }
)";
    const std::shared_ptr<const Program> bounded_program = compile_ok(bounded, hosts);
    REQUIRE(bounded_program != nullptr);
    const RunResult bounded_result = run_program(bounded_program, hosts);
    REQUIRE(bounded_result.ok());
    CHECK(bounded_result.value.as_i32() == 0);

    const char* recursive = R"(
fn loop(n: i32) -> i32 {
    return loop(n + 1);
}
fn main() -> i32 { return loop(0); }
)";
    const std::shared_ptr<const Program> recursive_program = compile_ok(recursive, hosts);
    REQUIRE(recursive_program != nullptr);
    VmLimits limits;
    limits.call_depth = 8;
    const RunResult recursive_result = run_program(recursive_program, hosts, "main", {}, limits);
    CHECK(recursive_result.status == RunStatus::CallDepthExceeded);
    CHECK(recursive_result.error.find("call depth limit 8") != std::string::npos);
}

TEST_CASE(elan_instruction_budget) {
    HostRegistry hosts;
    make_hosts(hosts);

    const char* source = R"(
fn main() -> i32 {
    let i: i32 = 0;
    while (true) {
        i = i + 1;
    }
    return i;
}
)";
    const std::shared_ptr<const Program> program = compile_ok(source, hosts);
    REQUIRE(program != nullptr);
    VmLimits limits;
    limits.instruction_budget = 100;
    const RunResult result = run_program(program, hosts, "main", {}, limits);
    CHECK(result.status == RunStatus::BudgetExceeded);
    CHECK(result.instructions == 100);
    CHECK(result.error.find("instruction budget 100") != std::string::npos);
}

TEST_CASE(elan_integer_division_by_zero_policy) {
    HostRegistry hosts;
    make_hosts(hosts);

    CompileResult literal = compile_source("fn main() -> i32 { return 10 / 0; }", hosts);
    CHECK(!literal.ok());
    CHECK(has_message(literal.diagnostics, "integer division by zero"));

    CompileResult modulo = compile_source("fn main() -> i32 { return 10 % 0; }", hosts);
    CHECK(!modulo.ok());
    CHECK(has_message(modulo.diagnostics, "integer division by zero"));

    const char* source = R"(
fn divide(value: i32, divisor: i32) -> i32 { return value / divisor; }
fn main() -> i32 { return divide(10, 0); }
)";
    const std::shared_ptr<const Program> program = compile_ok(source, hosts);
    REQUIRE(program != nullptr);
    const RunResult result = run_program(program, hosts);
    CHECK(result.status == RunStatus::RuntimeError);
    CHECK(result.error.find("integer division by zero") != std::string::npos);

    CHECK(std::isinf(eval_f32("1.0 / 0.0", hosts)));
}

TEST_CASE(elan_integer_wrapping_and_truncation) {
    HostRegistry hosts;
    make_hosts(hosts);

    CHECK(eval_i32("2147483647 + 1", hosts) == -2147483647 - 1);
    CHECK(eval_i32("0 - 2147483647 - 1", hosts) == -2147483647 - 1);
    CHECK(eval_i32("-7 / 2", hosts) == -3);
    CHECK(eval_i32("-7 % 2", hosts) == -1);
    CHECK(eval_i32("7 / -2", hosts) == -3);
    CHECK(eval_i32("7 % -2", hosts) == 1);
    CHECK(eval_i32("(0 - 2147483647 - 1) / (0 - 1)", hosts) == -2147483647 - 1);
}

TEST_CASE(elan_string_escaping_and_comparison) {
    HostRegistry hosts;
    make_hosts(hosts);

    std::string captured;
    (void)hosts.add("echo", {Type::String}, Type::String,
                    [&captured](const HostCallContext& context, std::span<const Value> arguments,
                                std::string& error) -> Value {
                        if (arguments.size() != 1 || arguments[0].type != Type::String) {
                            error = "echo expects one string";
                            return Value::unit();
                        }
                        captured = context.strings[arguments[0].as_string_index()];
                        return arguments[0];
                    });

    const char* source = R"(fn main() -> string { return echo("a\nb\t\"c\"\\d\0e"); })";
    const std::shared_ptr<const Program> program = compile_ok(source, hosts);
    REQUIRE(program != nullptr);
    const RunResult result = run_program(program, hosts);
    REQUIRE(result.ok());
    std::string expected = "a\nb\t\"c\"\\d";
    expected.push_back('\0');
    expected.push_back('e');
    CHECK(captured == expected);
    CHECK(result.value.type == Type::String);
    CHECK(program->strings[result.value.as_string_index()] == expected);

    CHECK(eval_bool("\"alpha\" < \"beta\"", hosts));
    CHECK(eval_bool("\"same\" == \"same\"", hosts));
    CHECK(eval_bool("\"same\" != \"other\"", hosts));

    const LexResult bad_escape = lex("fn main() -> string { return \"a\\q\"; }");
    CHECK(!bad_escape.ok());
    CHECK(has_message(bad_escape.diagnostics, "unknown escape"));
}

TEST_CASE(elan_nan_and_infinity_literals) {
    HostRegistry hosts;
    make_hosts(hosts);

    const RunResult nan_result = run_expression(Type::F32, "nan", hosts);
    REQUIRE(nan_result.ok());
    CHECK(std::isnan(nan_result.value.as_f32()));

    const RunResult inf_result = run_expression(Type::F32, "inf", hosts);
    REQUIRE(inf_result.ok());
    CHECK(std::isinf(inf_result.value.as_f32()));
    CHECK(inf_result.value.as_f32() > 0.0f);

    const RunResult negative_inf = run_expression(Type::F32, "-inf", hosts);
    REQUIRE(negative_inf.ok());
    CHECK(negative_inf.value.as_f32() < 0.0f);

    CHECK(std::isinf(eval_f32("1.0 / 0.0", hosts)));
    CHECK(eval_f32("1.5 + 2.5", hosts) == 4.0f);
    CHECK(!eval_bool("nan == nan", hosts));
    CHECK(eval_bool("nan != nan", hosts));
}

TEST_CASE(elan_scriptvm_bytecode_roundtrip_and_disassembly) {
    HostRegistry hosts;
    make_hosts(hosts);

    const char* source = R"(
fn add(a: i32, b: i32) -> i32 { return a + b; }
fn main() -> i32 { return add(host_add(1, 2), 39); }
)";
    const std::shared_ptr<const Program> program = compile_ok(source, hosts);
    REQUIRE(program != nullptr);
    std::string error;
    REQUIRE(verify_program(*program, error));

    const std::vector<u8> first = serialize_program(*program);
    Program loaded;
    REQUIRE(deserialize_program(first, loaded, error));
    CHECK(error.empty());
    const std::vector<u8> second = serialize_program(loaded);
    CHECK(first == second);

    const std::shared_ptr<const Program> loaded_program = std::make_shared<Program>(std::move(loaded));
    const RunResult result = run_program(loaded_program, hosts);
    REQUIRE(result.ok());
    CHECK(result.value.as_i32() == 42);

    const std::string text = disassemble_program(*program);
    CHECK(text.find("fn main") != std::string::npos);
    CHECK(text.find("call") != std::string::npos);
    CHECK(text.find("add") != std::string::npos);
}

TEST_CASE(elan_bytecode_rejection_paths) {
    HostRegistry hosts;
    make_hosts(hosts);

    const std::shared_ptr<const Program> program = compile_ok("fn main() -> i32 { return 7; }", hosts);
    REQUIRE(program != nullptr);
    const std::vector<u8> original = serialize_program(*program);

    {
        std::vector<u8> corrupt = original;
        corrupt[corrupt.size() / 2] ^= 0xFFu;
        Program loaded;
        std::string error;
        CHECK(!deserialize_program(corrupt, loaded, error));
        CHECK(error.find("checksum") != std::string::npos);
    }
    {
        std::vector<u8> truncated = original;
        truncated.resize(truncated.size() - 5);
        Program loaded;
        std::string error;
        CHECK(!deserialize_program(truncated, loaded, error));
        CHECK(!error.empty());
    }
    {
        std::vector<u8> wrong_version = original;
        wrong_version[4] = 2;
        wrong_version[5] = 0;
        Program loaded;
        std::string error;
        CHECK(!deserialize_program(wrong_version, loaded, error));
        CHECK(error.find("version") != std::string::npos);
    }
    {
        std::vector<u8> short_file = original;
        short_file.resize(10);
        Program loaded;
        std::string error;
        CHECK(!deserialize_program(short_file, loaded, error));
        CHECK(!error.empty());
    }
    {
        std::vector<u8> wrong_magic = original;
        wrong_magic[0] = 'X';
        Program loaded;
        std::string error;
        CHECK(!deserialize_program(wrong_magic, loaded, error));
        CHECK(error.find("magic") != std::string::npos);
    }
}

TEST_CASE(elan_verifier_rejects_bad_operands) {
    Program program;
    program.strings.push_back("");
    program.strings.push_back("fn");

    Function function;
    function.name = "fn";
    function.return_type = Type::Unit;

    function.code.push_back(Instruction{Op::Jump, 0, 0, 99});
    function.lines.push_back(1);
    program.functions.push_back(function);
    std::string error;
    CHECK(!verify_program(program, error));
    CHECK(error.find("jump target") != std::string::npos);

    program.functions[0].code.clear();
    program.functions[0].lines.clear();
    program.functions[0].local_types.push_back(Type::I32);
    program.functions[0].code.push_back(Instruction{Op::LoadLocal, 0, 0, 4});
    program.functions[0].lines.push_back(1);
    CHECK(!verify_program(program, error));
    CHECK(error.find("local") != std::string::npos);

    program.functions[0].code.clear();
    program.functions[0].lines.clear();
    program.functions[0].code.push_back(Instruction{Op::CallHost, 0, 1, 5});
    program.functions[0].lines.push_back(1);
    CHECK(!verify_program(program, error));
    CHECK(error.find("string") != std::string::npos);

    program.functions[0].code.clear();
    program.functions[0].lines.clear();
    program.functions[0].code.push_back(Instruction{Op::Return, 0, 0, 0});
    program.functions[0].lines.push_back(1);
    CHECK(verify_program(program, error));
}

TEST_CASE(elan_hot_reload_keeps_the_last_good_program) {
    HostRegistry hosts;
    make_hosts(hosts);

    const std::filesystem::path path =
        test::process_temp_directory("whale_scriptvm_hot_reload_test") / "script.elan";
    std::error_code ignored;
    std::filesystem::remove(path, ignored);

    write_text_file(path, "fn main() -> i32 { return 1; }\n");
    HotReloader reloader(hosts, path.string(), CompileOptions{path.string()});
    std::string error;
    REQUIRE(reloader.load(error));
    CHECK(reloader.poll().state == ReloadState::Unchanged);

    std::shared_ptr<const Program> program = reloader.program_shared();
    REQUIRE(program != nullptr);
    CHECK(run_program(program, hosts).value.as_i32() == 1);

    write_text_file(path, "fn main() -> i32 { return 2; }\n");
    ReloadReport swapped = reloader.poll();
    CHECK(swapped.state == ReloadState::Swapped);
    program = reloader.program_shared();
    REQUIRE(program != nullptr);
    CHECK(run_program(program, hosts).value.as_i32() == 2);

    write_text_file(path, "fn main( -> i32 { return 3; }\n");
    ReloadReport failed = reloader.poll();
    CHECK(failed.state == ReloadState::Failed);
    CHECK(!failed.diagnostics.empty());
    program = reloader.program_shared();
    REQUIRE(program != nullptr);
    CHECK(run_program(program, hosts).value.as_i32() == 2);

    write_text_file(path, "fn main() -> i32 { return 3; }\n");
    ReloadReport recovered = reloader.poll();
    CHECK(recovered.state == ReloadState::Swapped);
    program = reloader.program_shared();
    REQUIRE(program != nullptr);
    CHECK(run_program(program, hosts).value.as_i32() == 3);

    std::filesystem::remove(path, ignored);
    ReloadReport missing = reloader.poll();
    CHECK(missing.state == ReloadState::Missing);
    program = reloader.program_shared();
    REQUIRE(program != nullptr);
    CHECK(run_program(program, hosts).value.as_i32() == 3);
}

TEST_CASE(elan_host_call_bounds_and_failures) {
    HostRegistry hosts;
    make_hosts(hosts);

    const std::shared_ptr<const Program> program =
        compile_ok("fn main() -> i32 { return host_add(1, 2); }", hosts);
    REQUIRE(program != nullptr);

    HostRegistry empty;
    const RunResult missing_host = run_program(program, empty);
    CHECK(missing_host.status == RunStatus::HostNotFound);
    CHECK(missing_host.error.find("host_add") != std::string::npos);

    HostRegistry wrong_return;
    (void)wrong_return.add(
        "host_add", {Type::I32, Type::I32}, Type::I32,
        [](const HostCallContext&, std::span<const Value>, std::string&) { return Value::f32_value(1.0f); });
    const RunResult wrong_type = run_program(program, wrong_return);
    CHECK(wrong_type.status == RunStatus::RuntimeError);
    CHECK(wrong_type.error.find("returned f32") != std::string::npos);

    HostRegistry failing;
    (void)failing.add("host_add", {Type::I32, Type::I32}, Type::I32,
                      [](const HostCallContext&, std::span<const Value>, std::string& error) {
                          error = "refused";
                          return Value::unit();
                      });
    const RunResult failure = run_program(program, failing);
    CHECK(failure.status == RunStatus::RuntimeError);
    CHECK(failure.error.find("refused") != std::string::npos);

    HostRegistry throwing;
    (void)throwing.add("host_add", {Type::I32, Type::I32}, Type::I32,
                       [](const HostCallContext&, std::span<const Value>, std::string&) -> Value {
                           throw std::runtime_error("boom");
                       });
    const RunResult thrown = run_program(program, throwing);
    CHECK(thrown.status == RunStatus::RuntimeError);
    CHECK(thrown.error.find("boom") != std::string::npos);
}

TEST_CASE(elan_entry_arguments_and_argument_errors) {
    HostRegistry hosts;
    make_hosts(hosts);

    const char* source = R"(
fn main(a: i32, b: f32, flag: bool, text: string) -> i32 {
    if (!flag) {
        return -1;
    }
    if (b <= 0.0) {
        return -2;
    }
    if (text != "ok") {
        return -3;
    }
    return a + 2;
}
)";
    const std::shared_ptr<const Program> program = compile_ok(source, hosts);
    REQUIRE(program != nullptr);
    u32 string_index = 0;
    for (usize index = 0; index < program->strings.size(); ++index) {
        if (program->strings[index] == "ok") {
            string_index = static_cast<u32>(index);
        }
    }
    REQUIRE(string_index != 0);

    const Value arguments[] = {Value::i32_value(5), Value::f32_value(1.0f), Value::bool_value(true),
                               Value::string_value(string_index)};
    const RunResult result = run_program(program, hosts, "main", arguments);
    REQUIRE(result.ok());
    CHECK(result.value.as_i32() == 7);

    const RunResult too_few = run_program(program, hosts);
    CHECK(too_few.status == RunStatus::ArgumentMismatch);

    const Value wrong_type[] = {Value::i32_value(5), Value::i32_value(1), Value::bool_value(true),
                                Value::string_value(string_index)};
    const RunResult mismatched = run_program(program, hosts, "main", wrong_type);
    CHECK(mismatched.status == RunStatus::ArgumentMismatch);

    const RunResult missing = run_program(program, hosts, "nope");
    CHECK(missing.status == RunStatus::EntryNotFound);
}

TEST_CASE(elan_diagnostics_carry_one_based_spans) {
    HostRegistry hosts;
    make_hosts(hosts);

    const CompileResult result = compile_source("fn main() -> i32 {\n  return missing;\n}\n", hosts);
    REQUIRE(!result.ok());
    bool found = false;
    for (const Diagnostic& diagnostic : result.diagnostics) {
        if (diagnostic.message.find("unknown identifier") != std::string::npos) {
            found = true;
            CHECK(diagnostic.span.line == 2);
            CHECK(diagnostic.span.column == 10);
            CHECK(diagnostic.span.length == 7);
        }
    }
    CHECK(found);
}

TEST_CASE(scriptvm_verified_program_skips_reverification) {
    HostRegistry hosts;
    make_hosts(hosts);
    const auto program = compile_ok("fn main() -> i32 { return 7; }", hosts);
    REQUIRE(program != nullptr);
    CHECK(program->verified);

    const std::vector<u8> bytes = serialize_program(*program);
    Program loaded;
    std::string error;
    REQUIRE(deserialize_program(bytes, loaded, error));
    CHECK(loaded.verified);

    // A hand-built or corrupted program does not carry the flag, so run() still
    // verifies it and fails closed.
    Program corrupted = *program;
    corrupted.verified = false;
    corrupted.functions[0].code.clear();
    auto handle = std::make_shared<Program>(std::move(corrupted));
    VM vm(handle, hosts);
    const RunResult rejected = vm.run("main", {});
    CHECK(rejected.status == RunStatus::BadProgram);
}

TEST_CASE(host_rebuild_guard_parity_normal_call) {
    GuardToggle guard(true);
    HostRegistry hosts;
    make_hosts(hosts);
    const u64 generation = hosts.generation();
    const std::shared_ptr<const Program> program = compile_host_add(hosts);
    REQUIRE(program != nullptr);

    const RunResult result = run_program(program, hosts);
    REQUIRE(result.ok());
    CHECK(result.value.as_i32() == 42);
    CHECK(hosts.generation() == generation);

    int rebuild_rejections = 0;
    if (result.error.find("rebuilt") != std::string::npos) {
        ++rebuild_rejections;
    }
    CHECK(rebuild_rejections == 0);
}

TEST_CASE(host_rebuild_guard_rejects_registry_rebuild) {
    GuardToggle guard(true);
    HostRegistry hosts;
    reset_rebuild_scenario(hosts);
    install_rebuilding_host_add(hosts);
    const std::shared_ptr<const Program> program = compile_host_add(hosts);
    REQUIRE(program != nullptr);
    g_rebuild.program = program;

    const RunResult result = run_program(program, hosts);
    CHECK(result.status != RunStatus::Ok);
    CHECK(result.error.find("rebuilt") != std::string::npos);
    CHECK(result.error.find(host_rebuild_error_message) != std::string::npos);
    CHECK(result.value.type == Type::Unit);
    CHECK(g_rebuild.rebuilds == 1);
    CHECK(g_rebuild.new_callback_calls == 0);

    int rebuild_rejections = 0;
    if (result.error.find("rebuilt") != std::string::npos) {
        ++rebuild_rejections;
    }
    CHECK(rebuild_rejections == 1);
}

TEST_CASE(host_rebuild_guard_replaces_stale_signature_error) {
    GuardToggle guard(true);
    HostRegistry hosts;
    reset_rebuild_scenario(hosts);
    g_rebuild.write_stale_error = true;
    install_rebuilding_host_add(hosts);
    const std::shared_ptr<const Program> program = compile_host_add(hosts);
    REQUIRE(program != nullptr);
    g_rebuild.program = program;

    const RunResult result = run_program(program, hosts);
    CHECK(result.status != RunStatus::Ok);
    CHECK(result.error.find("rebuilt") != std::string::npos);
    CHECK(result.error.find("expects") == std::string::npos);
    CHECK(g_rebuild.rebuilds == 1);
    CHECK(g_rebuild.new_callback_calls == 0);
}

TEST_CASE(host_rebuild_guard_same_signature_rebuild_and_recompile) {
    GuardToggle guard(true);
    HostRegistry hosts;
    reset_rebuild_scenario(hosts);
    g_rebuild.rebound_return_type = Type::I32;
    install_rebuilding_host_add(hosts);
    const std::shared_ptr<const Program> program = compile_host_add(hosts);
    REQUIRE(program != nullptr);
    g_rebuild.program = program;

    const RunResult rebuilt = run_program(program, hosts);
    CHECK(rebuilt.status != RunStatus::Ok);
    CHECK(rebuilt.error.find("rebuilt") != std::string::npos);
    CHECK(g_rebuild.rebuilds == 1);
    CHECK(g_rebuild.new_callback_calls == 0);

    // The rebound host has the same signature; only a fresh compile + run is
    // allowed to use it.
    const std::shared_ptr<const Program> fresh_program = compile_host_add(hosts);
    REQUIRE(fresh_program != nullptr);
    const RunResult fresh = run_program(fresh_program, hosts);
    REQUIRE(fresh.ok());
    CHECK(fresh.value.as_i32() == 7);
    CHECK(g_rebuild.new_callback_calls == 1);
}

TEST_CASE(host_rebuild_guard_nested_call_after_clear_fails_cleanly) {
    GuardToggle guard(true);
    HostRegistry hosts;
    reset_rebuild_scenario(hosts);
    g_rebuild.nested_while_unbound = true;
    install_rebuilding_host_add(hosts);
    const std::shared_ptr<const Program> program = compile_host_add(hosts);
    REQUIRE(program != nullptr);
    g_rebuild.program = program;

    const RunResult result = run_program(program, hosts);
    CHECK(result.status != RunStatus::Ok);
    CHECK(result.error.find("rebuilt") != std::string::npos);
    CHECK(g_rebuild.nested_clean_failures == 1);
    CHECK(g_rebuild.nested_error.find("not registered") != std::string::npos);
    CHECK(g_rebuild.rebuilds == 1);
    CHECK(g_rebuild.new_callback_calls == 0);
}

TEST_CASE(host_rebuild_guard_kill_switch_reproduces_v1) {
    GuardToggle guard(false);
    CHECK(!host_rebuild_guard_enabled());
    HostRegistry hosts;
    reset_rebuild_scenario(hosts);
    // v1 reads `host->return_type` after the callback; a silent rebuild would
    // make that read use-after-free and therefore non-deterministic. The stale
    // error path is the same rebuild input but returns before that read.
    g_rebuild.write_stale_error = true;
    install_rebuilding_host_add(hosts);
    const std::shared_ptr<const Program> program = compile_host_add(hosts);
    REQUIRE(program != nullptr);
    g_rebuild.program = program;

    const RunResult result = run_program(program, hosts);
    CHECK(result.status == RunStatus::RuntimeError);
    CHECK(result.error.find("expects") != std::string::npos);
    CHECK(result.error.find("rebuilt") == std::string::npos);
    CHECK(g_rebuild.rebuilds == 1);
    CHECK(g_rebuild.new_callback_calls == 0);

    int rebuild_rejections = 0;
    if (result.error.find("rebuilt") != std::string::npos) {
        ++rebuild_rejections;
    }
    CHECK(rebuild_rejections == 0);
}
