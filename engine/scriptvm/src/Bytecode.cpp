#include "whale/scriptvm/Bytecode.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <format>
#include <unordered_set>
#include <utility>

namespace whale::scriptvm {
namespace {

constexpr u32 kFnvOffset = 2166136261u;
constexpr u32 kFnvPrime = 16777619u;
constexpr u64 kFnv64Offset = 14695981039346656037ull;
constexpr u64 kFnv64Prime = 1099511628211ull;

u32 fnv1a32(std::span<const u8> bytes) noexcept {
    u32 hash = kFnvOffset;
    for (const u8 value : bytes) {
        hash ^= value;
        hash *= kFnvPrime;
    }
    return hash;
}

u64 fnv_mix(u64 hash, u64 value) noexcept {
    hash ^= value;
    hash *= kFnv64Prime;
    return hash;
}

u64 fnv_bytes(u64 hash, std::string_view bytes) noexcept {
    for (const char value : bytes) {
        hash = fnv_mix(hash, static_cast<u8>(value));
    }
    return hash;
}

// Process-wide opt-in and instrumentation. Both switches are relaxed atomics:
// the cache is per-Program and its correctness does not depend on cross-thread
// ordering (callers that share one Program across threads must already
// synchronise mutation of that Program).
std::atomic<bool> g_validation_cache_enabled{false};
std::atomic<u64> g_verification_count{0};
std::atomic<u64> g_externals_recheck_count{0};

void put_u8(std::vector<u8>& out, u8 value) {
    out.push_back(value);
}

void put_u16(std::vector<u8>& out, u16 value) {
    out.push_back(static_cast<u8>(value & 0xFFu));
    out.push_back(static_cast<u8>((value >> 8) & 0xFFu));
}

void put_u32(std::vector<u8>& out, u32 value) {
    out.push_back(static_cast<u8>(value & 0xFFu));
    out.push_back(static_cast<u8>((value >> 8) & 0xFFu));
    out.push_back(static_cast<u8>((value >> 16) & 0xFFu));
    out.push_back(static_cast<u8>((value >> 24) & 0xFFu));
}

void put_i32(std::vector<u8>& out, i32 value) {
    put_u32(out, std::bit_cast<u32>(value));
}

class Reader {
public:
    Reader(std::span<const u8> bytes, u32 start, u32 end, std::string& error)
        : bytes_(bytes), end_(end), position_(start), error_(error) {}

    [[nodiscard]] bool ok() const noexcept { return ok_; }
    [[nodiscard]] u32 position() const noexcept { return position_; }

    bool read_u8(u8& value) {
        if (!ensure(1)) {
            return false;
        }
        value = bytes_[position_++];
        return true;
    }

    bool read_u16(u16& value) {
        if (!ensure(2)) {
            return false;
        }
        value = static_cast<u16>(bytes_[position_]) |
                static_cast<u16>(static_cast<u16>(bytes_[position_ + 1]) << 8);
        position_ += 2;
        return true;
    }

    bool read_u32(u32& value) {
        if (!ensure(4)) {
            return false;
        }
        value = static_cast<u32>(bytes_[position_]) | (static_cast<u32>(bytes_[position_ + 1]) << 8) |
                (static_cast<u32>(bytes_[position_ + 2]) << 16) |
                (static_cast<u32>(bytes_[position_ + 3]) << 24);
        position_ += 4;
        return true;
    }

    bool read_i32(i32& value) {
        u32 raw = 0;
        if (!read_u32(raw)) {
            return false;
        }
        value = std::bit_cast<i32>(raw);
        return true;
    }

    bool read_string(u32 length, std::string& value) {
        if (length > kMaxStringBytes) {
            return fail(std::format("string length {} exceeds the {} byte limit", length, kMaxStringBytes));
        }
        if (!ensure(length)) {
            return false;
        }
        value.assign(reinterpret_cast<const char*>(bytes_.data() + position_), length);
        position_ += length;
        return true;
    }

    bool fail(std::string message) {
        ok_ = false;
        error_ = std::move(message);
        return false;
    }

private:
    bool ensure(u32 count) {
        if (!ok_) {
            return false;
        }
        if (count > end_ - position_) {
            return fail(std::format("truncated bytecode at offset {} (need {} byte(s))", position_, count));
        }
        return true;
    }

    std::span<const u8> bytes_;
    u32 end_ = 0;
    u32 position_ = 0;
    std::string& error_;
    bool ok_ = true;
};

bool valid_opcode(u8 raw) noexcept {
    return raw < static_cast<u8>(Op::Count);
}

bool verify_function(const Program& program, const Function& function, std::string& error) {
    if (function.name.empty()) {
        error = "function with an empty name";
        return false;
    }
    if (function.parameters.size() > kMaxParameters) {
        error = std::format("function '{}' has too many parameters", function.name);
        return false;
    }
    if (function.local_types.size() > kMaxLocals) {
        error = std::format("function '{}' has too many locals", function.name);
        return false;
    }
    if (function.local_types.size() < function.parameters.size()) {
        error = std::format("function '{}' local table is shorter than its parameter list", function.name);
        return false;
    }
    for (usize index = 0; index < function.parameters.size(); ++index) {
        if (function.local_types[index] != function.parameters[index]) {
            error =
                std::format("function '{}' parameter {} does not match its local type", function.name, index);
            return false;
        }
    }
    if (function.code.empty()) {
        error = std::format("function '{}' has no instructions", function.name);
        return false;
    }
    if (function.code.size() > kMaxInstructions) {
        error = std::format("function '{}' has too many instructions", function.name);
        return false;
    }
    if (function.lines.size() != function.code.size()) {
        error = std::format("function '{}' line table size does not match its code", function.name);
        return false;
    }

    bool has_return = false;
    for (usize pc = 0; pc < function.code.size(); ++pc) {
        const Instruction& instruction = function.code[pc];
        const u8 raw_opcode = static_cast<u8>(instruction.op);
        if (!valid_opcode(raw_opcode)) {
            error = std::format("function '{}' pc {} has unknown opcode {}", function.name, pc, raw_opcode);
            return false;
        }
        const auto local_operand = [&](const char* name) -> bool {
            if (instruction.imm < 0 || static_cast<u32>(instruction.imm) >= function.local_types.size()) {
                error = std::format("function '{}' pc {} {} local {} is out of range", function.name, pc,
                                    name, instruction.imm);
                return false;
            }
            return true;
        };
        const auto jump_operand = [&]() -> bool {
            if (instruction.imm < 0 || static_cast<u32>(instruction.imm) >= function.code.size()) {
                error = std::format("function '{}' pc {} jump target {} is out of range", function.name, pc,
                                    instruction.imm);
                return false;
            }
            return true;
        };
        const auto string_operand = [&](const char* name) -> bool {
            if (instruction.imm < 0 || static_cast<u32>(instruction.imm) >= program.strings.size()) {
                error = std::format("function '{}' pc {} {} string {} is out of range", function.name, pc,
                                    name, instruction.imm);
                return false;
            }
            return true;
        };

        switch (instruction.op) {
        case Op::LoadLocal:
        case Op::StoreLocal:
            if (!local_operand("local operand")) {
                return false;
            }
            break;
        case Op::PushString:
        case Op::CallHost:
            if (!string_operand("string operand")) {
                return false;
            }
            break;
        case Op::Jump:
        case Op::JumpIfFalse:
        case Op::JumpIfTrue:
            if (!jump_operand()) {
                return false;
            }
            break;
        case Op::Call: {
            if (instruction.imm < 0 || static_cast<u32>(instruction.imm) >= program.functions.size()) {
                error = std::format("function '{}' pc {} call target {} is out of range", function.name, pc,
                                    instruction.imm);
                return false;
            }
            const Function& callee = program.functions[static_cast<usize>(instruction.imm)];
            if (static_cast<usize>(instruction.b) != callee.parameters.size()) {
                error = std::format("function '{}' pc {} calls '{}' with {} argument(s), expected {}",
                                    function.name, pc, callee.name, instruction.b, callee.parameters.size());
                return false;
            }
            break;
        }
        case Op::Return:
            has_return = true;
            break;
        default:
            break;
        }
    }
    if (!has_return) {
        error = std::format("function '{}' has no return instruction", function.name);
        return false;
    }
    return true;
}

} // namespace

const char* op_name(Op op) noexcept {
    switch (op) {
    case Op::Nop:
        return "nop";
    case Op::PushI32:
        return "push_i32";
    case Op::PushF32:
        return "push_f32";
    case Op::PushBool:
        return "push_bool";
    case Op::PushString:
        return "push_string";
    case Op::PushUnit:
        return "push_unit";
    case Op::LoadLocal:
        return "load_local";
    case Op::StoreLocal:
        return "store_local";
    case Op::Pop:
        return "pop";
    case Op::AddI32:
        return "add_i32";
    case Op::SubI32:
        return "sub_i32";
    case Op::MulI32:
        return "mul_i32";
    case Op::DivI32:
        return "div_i32";
    case Op::ModI32:
        return "mod_i32";
    case Op::AddF32:
        return "add_f32";
    case Op::SubF32:
        return "sub_f32";
    case Op::MulF32:
        return "mul_f32";
    case Op::DivF32:
        return "div_f32";
    case Op::NegI32:
        return "neg_i32";
    case Op::NegF32:
        return "neg_f32";
    case Op::CmpEqI32:
        return "cmp_eq_i32";
    case Op::CmpNeI32:
        return "cmp_ne_i32";
    case Op::CmpLtI32:
        return "cmp_lt_i32";
    case Op::CmpLeI32:
        return "cmp_le_i32";
    case Op::CmpGtI32:
        return "cmp_gt_i32";
    case Op::CmpGeI32:
        return "cmp_ge_i32";
    case Op::CmpEqF32:
        return "cmp_eq_f32";
    case Op::CmpNeF32:
        return "cmp_ne_f32";
    case Op::CmpLtF32:
        return "cmp_lt_f32";
    case Op::CmpLeF32:
        return "cmp_le_f32";
    case Op::CmpGtF32:
        return "cmp_gt_f32";
    case Op::CmpGeF32:
        return "cmp_ge_f32";
    case Op::CmpEqBool:
        return "cmp_eq_bool";
    case Op::CmpNeBool:
        return "cmp_ne_bool";
    case Op::CmpEqString:
        return "cmp_eq_string";
    case Op::CmpNeString:
        return "cmp_ne_string";
    case Op::CmpLtString:
        return "cmp_lt_string";
    case Op::CmpLeString:
        return "cmp_le_string";
    case Op::CmpGtString:
        return "cmp_gt_string";
    case Op::CmpGeString:
        return "cmp_ge_string";
    case Op::Not:
        return "not";
    case Op::Jump:
        return "jump";
    case Op::JumpIfFalse:
        return "jump_if_false";
    case Op::JumpIfTrue:
        return "jump_if_true";
    case Op::Call:
        return "call";
    case Op::CallHost:
        return "call_host";
    case Op::Return:
        return "return";
    case Op::Count:
        break;
    }
    return "?";
}

const Function* Program::find(std::string_view name) const noexcept {
    for (const Function& function : functions) {
        if (function.name == name) {
            return &function;
        }
    }
    return nullptr;
}

Function* Program::find(std::string_view name) noexcept {
    for (Function& function : functions) {
        if (function.name == name) {
            return &function;
        }
    }
    return nullptr;
}

bool verify_program(const Program& program, std::string& error) {
    error.clear();
    if (program.functions.empty()) {
        error = "program has no functions";
        return false;
    }
    if (program.strings.empty()) {
        error = "program string pool is empty";
        return false;
    }
    if (!program.strings[0].empty()) {
        error = "program string pool index 0 must be the empty string";
        return false;
    }
    for (const std::string& text : program.strings) {
        if (text.size() > kMaxStringBytes) {
            error = "program contains a string longer than the limit";
            return false;
        }
    }

    std::unordered_set<std::string> names;
    for (const Function& function : program.functions) {
        if (!names.insert(function.name).second) {
            error = std::format("duplicate function '{}'", function.name);
            return false;
        }
        if (std::find(program.strings.begin(), program.strings.end(), function.name) ==
            program.strings.end()) {
            error = std::format("function '{}' is missing from the string pool", function.name);
            return false;
        }
        if (!verify_function(program, function, error)) {
            return false;
        }
    }
    return true;
}

void set_validation_cache_enabled(bool enabled) noexcept {
    g_validation_cache_enabled.store(enabled, std::memory_order_relaxed);
}

bool validation_cache_enabled() noexcept {
    return g_validation_cache_enabled.load(std::memory_order_relaxed);
}

bool verify_program_counted(const Program& program, std::string& error) {
    g_verification_count.fetch_add(1, std::memory_order_relaxed);
    return verify_program(program, error);
}

u64 verification_count() noexcept {
    return g_verification_count.load(std::memory_order_relaxed);
}

u64 externals_recheck_count() noexcept {
    return g_externals_recheck_count.load(std::memory_order_relaxed);
}

void note_externals_recheck() noexcept {
    g_externals_recheck_count.fetch_add(1, std::memory_order_relaxed);
}

void reset_validation_counters() noexcept {
    g_verification_count.store(0, std::memory_order_relaxed);
    g_externals_recheck_count.store(0, std::memory_order_relaxed);
}

u64 validation_input_hash(const Program& program) noexcept {
    u64 hash = kFnv64Offset;
    hash = fnv_mix(hash, program.strings.size());
    for (const std::string& text : program.strings) {
        hash = fnv_mix(hash, text.size());
        hash = fnv_bytes(hash, text);
    }
    hash = fnv_mix(hash, program.functions.size());
    for (const Function& function : program.functions) {
        hash = fnv_mix(hash, function.name.size());
        hash = fnv_bytes(hash, function.name);
        hash = fnv_mix(hash, function.parameters.size());
        for (const Type type : function.parameters) {
            hash = fnv_mix(hash, static_cast<u8>(type));
        }
        hash = fnv_mix(hash, function.local_types.size());
        for (const Type type : function.local_types) {
            hash = fnv_mix(hash, static_cast<u8>(type));
        }
        hash = fnv_mix(hash, function.code.size());
        for (const Instruction& instruction : function.code) {
            hash = fnv_mix(hash, static_cast<u8>(instruction.op));
            hash = fnv_mix(hash, instruction.b);
            hash = fnv_mix(hash, std::bit_cast<u32>(instruction.imm));
        }
        // The verifier checks the line table's size, never the line values.
        hash = fnv_mix(hash, function.lines.size());
    }
    return hash;
}

bool validation_cached(const Program& program) noexcept {
    return program.validation_cache_valid;
}

u64 cached_program_hash(const Program& program) noexcept {
    return program.validation_program_hash;
}

u64 cached_externals_hash(const Program& program) noexcept {
    return program.validation_externals_hash;
}

u64 cached_host_generation(const Program& program) noexcept {
    return program.validation_host_generation;
}

std::vector<u8> serialize_program(const Program& program) {
    std::vector<u8> out;
    out.reserve(64 + program.functions.size() * 64);
    out.push_back('E');
    out.push_back('L');
    out.push_back('N');
    out.push_back('B');
    put_u16(out, kFormatVersion);
    put_u16(out, 0);
    put_u32(out, static_cast<u32>(program.strings.size()));
    put_u32(out, static_cast<u32>(program.functions.size()));

    for (const std::string& text : program.strings) {
        put_u32(out, static_cast<u32>(text.size()));
        out.insert(out.end(), text.begin(), text.end());
    }

    for (const Function& function : program.functions) {
        u32 name_index = 0;
        for (usize index = 0; index < program.strings.size(); ++index) {
            if (program.strings[index] == function.name) {
                name_index = static_cast<u32>(index);
                break;
            }
        }
        put_u32(out, name_index);
        put_u32(out, static_cast<u32>(function.parameters.size()));
        put_u32(out, static_cast<u32>(function.local_types.size()));
        for (const Type type : function.local_types) {
            put_u8(out, static_cast<u8>(type));
        }
        put_u8(out, static_cast<u8>(function.return_type));
        put_u32(out, static_cast<u32>(function.code.size()));
        for (const Instruction& instruction : function.code) {
            put_u8(out, static_cast<u8>(instruction.op));
            put_u8(out, instruction.a);
            put_u16(out, instruction.b);
            put_i32(out, instruction.imm);
        }
        for (const u32 line : function.lines) {
            put_u32(out, line);
        }
    }

    const u32 checksum = fnv1a32(out);
    put_u32(out, checksum);
    return out;
}

bool deserialize_program(std::span<const u8> bytes, Program& out, std::string& error) {
    error.clear();
    if (bytes.size() < 20) {
        error = "truncated bytecode header";
        return false;
    }
    if (bytes[0] != 'E' || bytes[1] != 'L' || bytes[2] != 'N' || bytes[3] != 'B') {
        error = "not an Elan bytecode file (bad magic)";
        return false;
    }

    Reader header(bytes, 0, static_cast<u32>(bytes.size()), error);
    u8 ignored = 0;
    header.read_u8(ignored);
    header.read_u8(ignored);
    header.read_u8(ignored);
    header.read_u8(ignored);
    u16 version = 0;
    header.read_u16(version);
    if (version != kFormatVersion) {
        error = std::format("unsupported bytecode version {} (expected {})", version, kFormatVersion);
        return false;
    }
    u16 flags = 0;
    header.read_u16(flags);
    if (flags != 0) {
        error = std::format("unsupported bytecode flags 0x{:04x}", flags);
        return false;
    }

    const u32 content_end = static_cast<u32>(bytes.size()) - 4;
    // The checksum is the final four bytes.
    const u32 stored_checksum =
        static_cast<u32>(bytes[bytes.size() - 4]) | (static_cast<u32>(bytes[bytes.size() - 3]) << 8) |
        (static_cast<u32>(bytes[bytes.size() - 2]) << 16) | (static_cast<u32>(bytes[bytes.size() - 1]) << 24);
    const u32 actual_checksum = fnv1a32(bytes.subspan(0, bytes.size() - 4));
    if (stored_checksum != actual_checksum) {
        error = "bytecode checksum mismatch";
        return false;
    }

    Program parsed;
    Reader reader(bytes, 8, content_end, error);
    u32 string_count = 0;
    u32 function_count = 0;
    if (!reader.read_u32(string_count) || !reader.read_u32(function_count)) {
        return false;
    }
    if (string_count > kMaxStrings) {
        error = std::format("bytecode string count {} exceeds the limit", string_count);
        return false;
    }
    parsed.strings.reserve(string_count);
    for (u32 index = 0; index < string_count; ++index) {
        u32 length = 0;
        std::string text;
        if (!reader.read_u32(length) || !reader.read_string(length, text)) {
            return false;
        }
        parsed.strings.push_back(std::move(text));
    }

    if (function_count > kMaxFunctions) {
        error = std::format("bytecode function count {} exceeds the limit", function_count);
        return false;
    }
    parsed.functions.reserve(function_count);
    for (u32 index = 0; index < function_count; ++index) {
        Function function;
        u32 name_index = 0;
        u32 parameter_count = 0;
        u32 local_count = 0;
        if (!reader.read_u32(name_index) || name_index >= parsed.strings.size()) {
            if (error.empty()) {
                error = "function name index is out of range";
            }
            return false;
        }
        function.name = parsed.strings[name_index];
        if (!reader.read_u32(parameter_count) || parameter_count > kMaxParameters) {
            if (error.empty()) {
                error = "function parameter count is out of range";
            }
            return false;
        }
        if (!reader.read_u32(local_count) || local_count > kMaxLocals) {
            if (error.empty()) {
                error = "function local count is out of range";
            }
            return false;
        }
        if (parameter_count > local_count) {
            error = std::format("function '{}' parameter count exceeds its local count", function.name);
            return false;
        }
        function.local_types.reserve(local_count);
        for (u32 local = 0; local < local_count; ++local) {
            u8 raw = 0;
            if (!reader.read_u8(raw)) {
                return false;
            }
            if (!is_valid_type(raw)) {
                error = std::format("function '{}' has invalid local type {}", function.name, raw);
                return false;
            }
            function.local_types.push_back(static_cast<Type>(raw));
        }
        function.parameters.assign(function.local_types.begin(),
                                   function.local_types.begin() +
                                       static_cast<std::ptrdiff_t>(parameter_count));
        u8 return_raw = 0;
        if (!reader.read_u8(return_raw)) {
            return false;
        }
        if (!is_valid_type(return_raw)) {
            error = std::format("function '{}' has invalid return type {}", function.name, return_raw);
            return false;
        }
        function.return_type = static_cast<Type>(return_raw);

        u32 code_count = 0;
        if (!reader.read_u32(code_count) || code_count > kMaxInstructions) {
            if (error.empty()) {
                error = "function instruction count is out of range";
            }
            return false;
        }
        function.code.reserve(code_count);
        function.lines.reserve(code_count);
        for (u32 pc = 0; pc < code_count; ++pc) {
            u8 opcode = 0;
            u8 a = 0;
            u16 b = 0;
            i32 imm = 0;
            if (!reader.read_u8(opcode) || !reader.read_u8(a) || !reader.read_u16(b) ||
                !reader.read_i32(imm)) {
                return false;
            }
            if (!valid_opcode(opcode)) {
                error = std::format("function '{}' pc {} has unknown opcode {}", function.name, pc, opcode);
                return false;
            }
            function.code.push_back(Instruction{static_cast<Op>(opcode), a, b, imm});
        }
        for (u32 pc = 0; pc < code_count; ++pc) {
            u32 line = 0;
            if (!reader.read_u32(line)) {
                return false;
            }
            function.lines.push_back(line);
        }
        parsed.functions.push_back(std::move(function));
    }

    if (reader.position() != content_end) {
        error = "trailing bytes after the function table";
        return false;
    }
    if (!verify_program(parsed, error)) {
        return false;
    }
    parsed.verified = true;
    if (validation_cache_enabled()) {
        // seed the validated-input cache
        // from the decoded bytes (no wire change). Host externals are not part of
        // the format, so VM::run() captures them on its first validated run.
        parsed.validation_program_hash = validation_input_hash(parsed);
        parsed.validation_externals_hash = 0;
        parsed.validation_host_generation = 0;
        parsed.validation_cache_valid = true;
    }
    out = std::move(parsed);
    return true;
}

std::string disassemble_program(const Program& program) {
    std::string out = std::format("; Elan bytecode v{}: {} string(s), {} function(s)\n", kFormatVersion,
                                  program.strings.size(), program.functions.size());
    for (const Function& function : program.functions) {
        out += std::format(
            "fn {}({}) -> {} locals={}\n", function.name,
            [&]() {
                std::string parameters;
                for (usize index = 0; index < function.parameters.size(); ++index) {
                    if (index != 0) {
                        parameters += ", ";
                    }
                    parameters += type_name(function.parameters[index]);
                }
                return parameters;
            }(),
            type_name(function.return_type), function.local_types.size());
        for (usize pc = 0; pc < function.code.size(); ++pc) {
            const Instruction& instruction = function.code[pc];
            const u32 line = pc < function.lines.size() ? function.lines[pc] : 0;
            std::string line_text = line == 0 ? std::string("-") : std::to_string(line);
            out += std::format("  {:>4}  {:04}  {:<14}", line_text, pc, op_name(instruction.op));
            switch (instruction.op) {
            case Op::PushI32:
                out += std::format("{}", instruction.imm);
                break;
            case Op::PushF32: {
                const f32 value = std::bit_cast<f32>(static_cast<u32>(instruction.imm));
                if (std::isnan(value)) {
                    out += "nan";
                } else if (std::isinf(value)) {
                    out += value < 0.0f ? "-inf" : "inf";
                } else {
                    out += std::format("{:.9g}", static_cast<f64>(value));
                }
                break;
            }
            case Op::PushBool:
                out += instruction.imm != 0 ? "true" : "false";
                break;
            case Op::PushString:
            case Op::CallHost:
                if (instruction.imm >= 0 && static_cast<u32>(instruction.imm) < program.strings.size()) {
                    out += quote_string(program.strings[static_cast<usize>(instruction.imm)]);
                } else {
                    out += std::format("<string#{}>", instruction.imm);
                }
                if (instruction.op == Op::CallHost) {
                    out += std::format(" ({} args)", instruction.b);
                }
                break;
            case Op::LoadLocal:
            case Op::StoreLocal:
                out += std::format("#{}", instruction.imm);
                break;
            case Op::Jump:
            case Op::JumpIfFalse:
            case Op::JumpIfTrue:
                out += std::format("-> {:04}", instruction.imm);
                break;
            case Op::Call:
                if (instruction.imm >= 0 && static_cast<u32>(instruction.imm) < program.functions.size()) {
                    out += std::format("{} ({} args)",
                                       program.functions[static_cast<usize>(instruction.imm)].name,
                                       instruction.b);
                } else {
                    out += std::format("<function#> ({})", instruction.b);
                }
                break;
            default:
                break;
            }
            out.push_back('\n');
        }
        out.push_back('\n');
    }
    return out;
}

} // namespace whale::scriptvm
