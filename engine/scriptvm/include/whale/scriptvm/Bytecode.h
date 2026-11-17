#pragma once

#include "whale/scriptvm/Types.h"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::scriptvm {

// Stable opcode numbers. Append new opcodes; never renumber an existing one.
// Operand fields are `a` (unused today), `b` (call argument count) and `imm`
// (literal, slot, jump target, string index or callee index).
enum class Op : u8 {
    Nop = 0,
    PushI32,
    PushF32,
    PushBool,
    PushString,
    PushUnit,
    LoadLocal,
    StoreLocal,
    Pop,
    AddI32,
    SubI32,
    MulI32,
    DivI32,
    ModI32,
    AddF32,
    SubF32,
    MulF32,
    DivF32,
    NegI32,
    NegF32,
    CmpEqI32,
    CmpNeI32,
    CmpLtI32,
    CmpLeI32,
    CmpGtI32,
    CmpGeI32,
    CmpEqF32,
    CmpNeF32,
    CmpLtF32,
    CmpLeF32,
    CmpGtF32,
    CmpGeF32,
    CmpEqBool,
    CmpNeBool,
    CmpEqString,
    CmpNeString,
    CmpLtString,
    CmpLeString,
    CmpGtString,
    CmpGeString,
    Not,
    Jump,
    JumpIfFalse,
    JumpIfTrue,
    Call,
    CallHost,
    Return,
    Count,
};

inline constexpr u16 kFormatVersion = 1;
inline constexpr u32 kMaxFunctions = 4096;
inline constexpr u32 kMaxStrings = 65536;
inline constexpr u32 kMaxParameters = 32;
inline constexpr u32 kMaxLocals = 65535;
inline constexpr u32 kMaxInstructions = 1'000'000;
inline constexpr u32 kMaxStringBytes = 1u << 20;

struct Instruction {
    Op op = Op::Nop;
    u8 a = 0;
    u16 b = 0;
    i32 imm = 0;
};

static_assert(sizeof(Instruction) == 8, "instruction layout is part of the bytecode contract");
static_assert(sizeof(Op) == 1);

struct Function {
    std::string name;
    std::vector<Type> parameters;
    Type return_type = Type::Unit;
    // Indexed by local slot. The first `parameters.size()` entries repeat the
    // parameter types; the rest are `let` slots.
    std::vector<Type> local_types;
    std::vector<Instruction> code;
    // One 1-based source line per instruction, or 0 when unknown.
    std::vector<u32> lines;
};

struct Program {
    // Index 0 is always the empty string so an uninitialised string local is a
    // valid, deterministic value.
    std::vector<std::string> strings;
    std::vector<Function> functions;
    // Set by compile_source()/deserialize_program() once verify_program() has
    // accepted the program. VM::run() trusts this flag so a per-frame script does
    // not re-verify an O(program) invariant. In-place mutation of a verified
    // program must clear it (or call verify_program again), otherwise run() will
    // not observe the change.
    bool verified = false;

    // ---- validated-input cache: in-memory only, never serialized ----
    // was no code
    // Whale has no RigVM property-type cache, so the "cheaper operand
    // pass" is NOT ported — only the validated-input cache and the host-external
    // recheck are. These fields are mutable so a `shared_ptr<const Program>` can
    // refresh them from VM::run() without changing the program's value semantics.
    mutable u64 validation_program_hash = 0;
    mutable u64 validation_externals_hash = 0;
    mutable u64 validation_host_generation = 0;
    mutable bool validation_cache_valid = false;

    [[nodiscard]] const Function* find(std::string_view name) const noexcept;
    [[nodiscard]] Function* find(std::string_view name) noexcept;
};

[[nodiscard]] const char* op_name(Op op) noexcept;

// Structural checks: distinct non-empty function names, valid type tags,
// parameter/local consistency, operand and jump bounds, call arity and one
// reachable Return per function. It does not need a host registry; host calls
// are checked against the registry when the VM runs.
[[nodiscard]] bool verify_program(const Program& program, std::string& error);

// ---- opt-in validated-input cache (process-wide, default OFF) ----
// With the switch OFF, VM::run() keeps the original sticky `verified` path
// unchanged. With it ON, VM::run() hashes exactly the inputs verify_program()
// reads (plus the bound host externals) and skips verification on a hit.
void set_validation_cache_enabled(bool enabled) noexcept;
[[nodiscard]] bool validation_cache_enabled() noexcept;

// Thin instrumented seam: identical semantics to verify_program(), but counts
// the verification so tests can observe cache hits. The counters are
// process-wide and may be snapshotted/reset between scenarios.
[[nodiscard]] bool verify_program_counted(const Program& program, std::string& error);
[[nodiscard]] u64 verification_count() noexcept;
[[nodiscard]] u64 externals_recheck_count() noexcept;
void note_externals_recheck() noexcept;
void reset_validation_counters() noexcept;

// Hash of precisely the bytes verify_program() inspects. `Instruction::a`,
// line *contents* and function return types are deliberately excluded: the
// verifier never reads them. Instruction counts and the line-table *size* are
// included because the verifier checks those.
[[nodiscard]] u64 validation_input_hash(const Program& program) noexcept;

// Read-only views of the cache record (for tests and for the VM's hit check).
[[nodiscard]] bool validation_cached(const Program& program) noexcept;
[[nodiscard]] u64 cached_program_hash(const Program& program) noexcept;
[[nodiscard]] u64 cached_externals_hash(const Program& program) noexcept;
[[nodiscard]] u64 cached_host_generation(const Program& program) noexcept;

// Versioned, little-endian `.whalebc` encoding. The trailer is a 32-bit FNV-1a
// checksum over every preceding byte. Deserialisation rejects wrong versions,
// truncated input, a bad checksum and any program that fails verify_program().
[[nodiscard]] std::vector<u8> serialize_program(const Program& program);
[[nodiscard]] bool deserialize_program(std::span<const u8> bytes, Program& out, std::string& error);

[[nodiscard]] std::string disassemble_program(const Program& program);

} // namespace whale::scriptvm
