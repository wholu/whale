#include "whale/scriptvm/Bytecode.h"
#include "whale/scriptvm/Compiler.h"
#include "whale/scriptvm/Host.h"
#include "whale/scriptvm/VM.h"
#include "test_framework.h"

#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::scriptvm;

namespace {

// The validated-input switch is process-wide and defaults OFF. Every case
// restores both it and the shared counters so the cases stay order-independent.
struct CacheToggle {
    explicit CacheToggle(bool enabled) : previous(validation_cache_enabled()) {
        set_validation_cache_enabled(enabled);
    }
    ~CacheToggle() { set_validation_cache_enabled(previous); }
    CacheToggle(const CacheToggle&) = delete;
    CacheToggle& operator=(const CacheToggle&) = delete;

    bool previous;
};

struct CounterReset {
    CounterReset() { reset_validation_counters(); }
    ~CounterReset() { reset_validation_counters(); }
    CounterReset(const CounterReset&) = delete;
    CounterReset& operator=(const CounterReset&) = delete;
};

void make_hosts(HostRegistry& hosts) {
    register_demo_hosts(hosts);
}

std::shared_ptr<const Program> compile_ok(const std::string& source, const HostRegistry& hosts) {
    CompileResult result = compile_source(source, hosts);
    CHECK(result.ok());
    return result.program;
}

std::shared_ptr<Program> make_jump_program() {
    auto program = std::make_shared<Program>();
    program->strings.push_back("");
    program->strings.push_back("main");
    Function function;
    function.name = "main";
    function.return_type = Type::I32;
    // Push a value, jump over a nop, return it. The jump target at pc 1 is the
    // operand the mutation cases corrupt and repair.
    function.code.push_back(Instruction{Op::PushI32, 0, 0, 7});
    function.code.push_back(Instruction{Op::Jump, 0, 0, 3});
    function.code.push_back(Instruction{Op::Nop, 0, 0, 0});
    function.code.push_back(Instruction{Op::Return, 0, 0, 0});
    function.lines.assign(4, 1);
    program->functions.push_back(std::move(function));
    program->verified = true;
    return program;
}

} // namespace

TEST_CASE(bytecode_validation_cache_hit_and_opt_out) {
    CacheToggle cache(true);
    CounterReset counters;
    CHECK(validation_cache_enabled());

    HostRegistry hosts;
    make_hosts(hosts);
    const auto compiled = compile_ok("fn main() -> i32 { return 7; }", hosts);
    REQUIRE(compiled != nullptr);
    auto program = std::make_shared<Program>(*compiled);

    VM vm(program, hosts);
    const RunResult first = vm.run("main", {});
    REQUIRE(first.ok());
    CHECK(first.value.as_i32() == 7);
    CHECK(verification_count() == 1); // the first run seeds the cache

    // With the cache on, later runs with unchanged inputs verify nothing.
    reset_validation_counters();
    for (int index = 0; index < 2; ++index) {
        REQUIRE(vm.run("main", {}).ok());
    }
    CHECK(verification_count() == 0);
    CHECK(externals_recheck_count() == 0);

    // Opt out: with the sticky flag cleared the default path verifies each run.
    set_validation_cache_enabled(false);
    CHECK(!validation_cache_enabled());
    program->verified = false;
    reset_validation_counters();
    for (int index = 0; index < 3; ++index) {
        REQUIRE(vm.run("main", {}).ok());
    }
    CHECK(verification_count() == 3);
}

TEST_CASE(bytecode_validation_cache_code_mutation_clears_hash) {
    CacheToggle cache(true);
    CounterReset counters;

    HostRegistry hosts;
    make_hosts(hosts);
    const std::shared_ptr<Program> program = make_jump_program();
    VM vm(program, hosts);

    REQUIRE(vm.run("main", {}).ok());
    REQUIRE(validation_cached(*program));
    const u64 original_hash = cached_program_hash(*program);
    CHECK(original_hash != 0);
    CHECK(original_hash == validation_input_hash(*program));

    // The sticky flag stays set, but the hashed operand no longer matches.
    program->verified = true;
    program->functions[0].code[1].imm = 99;
    reset_validation_counters();
    const RunResult rejected = vm.run("main", {});
    CHECK(rejected.status == RunStatus::BadProgram);
    CHECK(rejected.error.find("jump target") != std::string::npos);
    CHECK(!validation_cached(*program));
    CHECK(cached_program_hash(*program) == 0);
    CHECK(verification_count() == 1);

    program->functions[0].code[1].imm = 3;
    reset_validation_counters();
    const RunResult restored = vm.run("main", {});
    REQUIRE(restored.ok());
    CHECK(restored.value.as_i32() == 7);
    CHECK(verification_count() == 1);
    CHECK(validation_cached(*program));
    CHECK(cached_program_hash(*program) == original_hash);
}

TEST_CASE(bytecode_validation_cache_string_pool_mutation_reverifies) {
    CacheToggle cache(true);
    CounterReset counters;

    HostRegistry hosts;
    make_hosts(hosts);
    const auto compiled = compile_ok("fn main() -> i32 { return 7; }", hosts);
    REQUIRE(compiled != nullptr);
    auto program = std::make_shared<Program>(*compiled);
    VM vm(program, hosts);

    REQUIRE(vm.run("main", {}).ok());
    const u64 before = cached_program_hash(*program);
    CHECK(before != 0);

    // Adding an unused string changes a pool the verifier reads (it checks that
    // every function name is present), while the code itself is untouched.
    program->strings.push_back("unused");
    reset_validation_counters();
    const RunResult result = vm.run("main", {});
    REQUIRE(result.ok());
    CHECK(result.value.as_i32() == 7);
    CHECK(verification_count() == 1);
    CHECK(cached_program_hash(*program) != before);
    CHECK(cached_program_hash(*program) == validation_input_hash(*program));
    CHECK(externals_recheck_count() == 0); // host generation did not change
}

TEST_CASE(bytecode_validation_cache_host_externals_recheck) {
    CacheToggle cache(true);
    CounterReset counters;

    HostRegistry hosts_a;
    make_hosts(hosts_a);
    const auto compiled =
        compile_ok("fn main() -> i32 { return host_add(20, 22); }", hosts_a);
    REQUIRE(compiled != nullptr);
    auto program = std::make_shared<Program>(*compiled);
    VM vm_a(program, hosts_a);

    REQUIRE(vm_a.run("main", {}).ok());
    const u64 generation_a = hosts_a.generation();
    const u64 externals_a = cached_externals_hash(*program);
    CHECK(cached_host_generation(*program) == generation_a);
    reset_validation_counters();

    HostRegistry hosts_b;
    REQUIRE(hosts_b.add("host_add", {Type::I32}, Type::I32,
                        [](const HostCallContext&, std::span<const Value>, std::string&) -> Value {
                            return Value::i32_value(0);
                        }));
    VM vm_b(program, hosts_b);
    const RunResult changed = vm_b.run("main", {});
    CHECK(changed.status == RunStatus::HostNotFound);
    CHECK(changed.error.find("host signature changed") != std::string::npos);
    CHECK(changed.error.find("expects 1 argument") != std::string::npos);
    CHECK(externals_recheck_count() == 1);
    // The rejected run must not commit a new host record.
    CHECK(cached_host_generation(*program) == generation_a);
    CHECK(cached_externals_hash(*program) == externals_a);

    // Binding the original registry again is a plain cache hit: no recheck.
    reset_validation_counters();
    const RunResult same = vm_a.run("main", {});
    REQUIRE(same.ok());
    CHECK(same.value.as_i32() == 42);
    CHECK(verification_count() == 0);
    CHECK(externals_recheck_count() == 0);
}

TEST_CASE(bytecode_validation_cache_failed_validation_leaves_no_cache) {
    CacheToggle cache(true);
    CounterReset counters;

    HostRegistry hosts;
    make_hosts(hosts);
    const std::shared_ptr<Program> program = make_jump_program();
    program->functions[0].code[1].imm = 99; // out-of-range jump target
    VM vm(program, hosts);

    reset_validation_counters();
    const RunResult rejected = vm.run("main", {});
    CHECK(rejected.status == RunStatus::BadProgram);
    CHECK(rejected.error.find("jump target") != std::string::npos);
    CHECK(!validation_cached(*program));
    CHECK(cached_program_hash(*program) == 0);
    CHECK(verification_count() == 1);

    program->functions[0].code[1].imm = 3;
    reset_validation_counters();
    const RunResult repaired = vm.run("main", {});
    REQUIRE(repaired.ok());
    CHECK(repaired.value.as_i32() == 7);
    CHECK(verification_count() == 1);
    CHECK(validation_cached(*program));
    CHECK(cached_program_hash(*program) == validation_input_hash(*program));
}

TEST_CASE(bytecode_validation_cache_deserialize_parity) {
    CacheToggle cache(true);
    CounterReset counters;

    HostRegistry hosts;
    make_hosts(hosts);
    const auto compiled = compile_ok("fn main() -> i32 { return 7; }", hosts);
    REQUIRE(compiled != nullptr);
    const std::vector<u8> bytes = serialize_program(*compiled);

    Program decoded;
    std::string error;
    REQUIRE(deserialize_program(bytes, decoded, error));
    CHECK(error.empty());
    CHECK(validation_cached(decoded));
    CHECK(cached_program_hash(decoded) != 0);
    CHECK(cached_program_hash(decoded) == validation_input_hash(decoded));

    auto program = std::make_shared<Program>(std::move(decoded));
    VM vm(program, hosts);
    reset_validation_counters();
    const RunResult first = vm.run("main", {});
    REQUIRE(first.ok());
    CHECK(first.value.as_i32() == 7);
    // Deserialisation seeded the input hash, so the first run verifies nothing.
    CHECK(verification_count() == 0);
    CHECK(validation_cached(*program));

    const u64 seeded = cached_program_hash(*program);
    // Mutating a decoded program changes the hash and forces re-verification.
    program->functions[0].code[0].imm = 11;
    reset_validation_counters();
    const RunResult mutated = vm.run("main", {});
    REQUIRE(mutated.ok());
    CHECK(mutated.value.as_i32() == 11);
    CHECK(verification_count() == 1);
    CHECK(cached_program_hash(*program) != seeded);
    CHECK(cached_program_hash(*program) == validation_input_hash(*program));
}
