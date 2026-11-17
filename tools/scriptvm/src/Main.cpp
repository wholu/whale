#include "whale/scriptvm/Compiler.h"
#include "whale/scriptvm/HotReload.h"
#include "whale/scriptvm/VM.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace whale;
using namespace whale::scriptvm;

namespace {

constexpr usize kMaxBytecodeBytes = 64u * 1024u * 1024u;

void print_usage() {
    std::fputs("usage:\n"
               "  whale_scriptvm compile <src.elan> <out.whalebc>\n"
               "  whale_scriptvm run <src.elan|file.whalebc> [--entry name] [--arg value]...\n"
               "                    [--budget n] [--depth n]\n"
               "  whale_scriptvm disasm <src.elan|file.whalebc>\n"
               "  whale_scriptvm verify <src.elan|file.whalebc>\n",
               stdout);
}

bool read_file(const std::string& path, std::string& out, std::string& error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        error = "cannot open '" + path + "'";
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 0 || static_cast<u64>(size) > kMaxBytecodeBytes) {
        error = "'" + path + "' is too large";
        return false;
    }
    file.seekg(0, std::ios::beg);
    out.resize(static_cast<usize>(size));
    if (size > 0 && !file.read(out.data(), static_cast<std::streamsize>(size))) {
        error = "cannot read '" + path + "'";
        return false;
    }
    return true;
}

bool write_file(const std::string& path, std::span<const u8> bytes, std::string& error) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        error = "cannot open '" + path + "' for writing";
        return false;
    }
    if (!bytes.empty()) {
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    if (!file) {
        error = "cannot write '" + path + "'";
        return false;
    }
    return true;
}

bool has_bytecode_extension(std::string_view path) {
    return path.size() >= 6 && path.substr(path.size() - 6) == ".whalebc";
}

void print_diagnostics(const std::string& path, const std::vector<Diagnostic>& diagnostics) {
    for (const Diagnostic& diagnostic : diagnostics) {
        const char* severity = diagnostic.severity == Severity::Error ? "error" : "warning";
        if (diagnostic.span.line != 0) {
            std::fprintf(stderr, "%s:%u:%u: %s: %s\n", path.c_str(), diagnostic.span.line,
                         diagnostic.span.column, severity, diagnostic.message.c_str());
        } else {
            std::fprintf(stderr, "%s: %s: %s\n", path.c_str(), severity, diagnostic.message.c_str());
        }
    }
}

struct LoadedProgram {
    bool ok = false;
    Program program;
    std::vector<Diagnostic> diagnostics;
    std::string error;
};

LoadedProgram load_program(const std::string& path, const HostRegistry& hosts) {
    LoadedProgram loaded;
    std::string bytes;
    if (!read_file(path, bytes, loaded.error)) {
        return loaded;
    }

    if (has_bytecode_extension(path)) {
        std::vector<u8> raw(bytes.begin(), bytes.end());
        if (!deserialize_program(raw, loaded.program, loaded.error)) {
            return loaded;
        }
        loaded.ok = true;
        return loaded;
    }

    CompileOptions options;
    options.source_name = path;
    CompileResult compiled =
        compile_source(std::string_view(bytes.data(), bytes.size()), hosts, std::move(options));
    loaded.diagnostics = std::move(compiled.diagnostics);
    if (!compiled.ok()) {
        loaded.error = "compilation failed";
        return loaded;
    }
    loaded.program = *compiled.program;
    loaded.ok = true;
    return loaded;
}

bool parse_u32(std::string_view text, u32& out) {
    if (text.empty()) {
        return false;
    }
    u64 value = 0;
    const auto conversion = std::from_chars(text.data(), text.data() + text.size(), value);
    if (conversion.ec != std::errc() || conversion.ptr != text.data() + text.size() ||
        value > 0xFFFFFFFFull) {
        return false;
    }
    out = static_cast<u32>(value);
    return true;
}

bool append_argument(Program& program, const std::string& raw, Type type, Value& out, std::string& error) {
    switch (type) {
    case Type::I32: {
        i64 parsed = 0;
        const auto conversion = std::from_chars(raw.data(), raw.data() + raw.size(), parsed);
        if (conversion.ec != std::errc() || conversion.ptr != raw.data() + raw.size() ||
            parsed < -2147483648ll || parsed > 2147483647ll) {
            error = "argument '" + raw + "' is not an i32";
            return false;
        }
        out = Value::i32_value(static_cast<i32>(parsed));
        return true;
    }
    case Type::F32: {
        f32 value = 0.0f;
        if (raw == "nan") {
            value = std::numeric_limits<f32>::quiet_NaN();
        } else if (raw == "inf" || raw == "+inf") {
            value = std::numeric_limits<f32>::infinity();
        } else if (raw == "-inf") {
            value = -std::numeric_limits<f32>::infinity();
        } else {
            f64 parsed = 0.0;
            const auto conversion = std::from_chars(raw.data(), raw.data() + raw.size(), parsed);
            if (conversion.ec != std::errc() || conversion.ptr != raw.data() + raw.size()) {
                error = "argument '" + raw + "' is not an f32";
                return false;
            }
            value = static_cast<f32>(parsed);
        }
        out = Value::f32_value(value);
        return true;
    }
    case Type::Bool:
        if (raw == "true") {
            out = Value::bool_value(true);
            return true;
        }
        if (raw == "false") {
            out = Value::bool_value(false);
            return true;
        }
        error = "argument '" + raw + "' is not a bool (true or false)";
        return false;
    case Type::String: {
        u32 index = 0;
        for (usize existing = 0; existing < program.strings.size(); ++existing) {
            if (program.strings[existing] == raw) {
                index = static_cast<u32>(existing);
                break;
            }
            if (existing + 1 == program.strings.size()) {
                index = static_cast<u32>(program.strings.size());
                program.strings.push_back(raw);
            }
        }
        out = Value::string_value(index);
        return true;
    }
    case Type::Unit:
        error = "unit parameters are not accepted on the command line";
        return false;
    }
    return false;
}

int command_compile(int argc, char** argv) {
    if (argc != 4) {
        print_usage();
        return 2;
    }
    const std::string source_path = argv[2];
    const std::string output_path = argv[3];
    std::string source;
    std::string error;
    if (!read_file(source_path, source, error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }

    HostRegistry hosts;
    register_demo_hosts(hosts);
    CompileOptions options;
    options.source_name = source_path;
    CompileResult compiled =
        compile_source(std::string_view(source.data(), source.size()), hosts, std::move(options));
    if (!compiled.ok()) {
        print_diagnostics(source_path, compiled.diagnostics);
        return 1;
    }

    const std::vector<u8> bytes = serialize_program(*compiled.program);
    if (!write_file(output_path, bytes, error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }
    std::printf("compiled %s -> %s (%zu bytes, %zu function(s))\n", source_path.c_str(), output_path.c_str(),
                bytes.size(), compiled.program->functions.size());
    return 0;
}

int command_run(int argc, char** argv) {
    if (argc < 3) {
        print_usage();
        return 2;
    }
    const std::string path = argv[2];
    std::string entry_name = "main";
    std::vector<std::string> raw_arguments;
    VmLimits limits;

    for (int index = 3; index < argc; ++index) {
        const std::string_view option = argv[index];
        if (option == "--entry" && index + 1 < argc) {
            entry_name = argv[++index];
        } else if (option == "--arg" && index + 1 < argc) {
            raw_arguments.emplace_back(argv[++index]);
        } else if (option == "--budget" && index + 1 < argc) {
            if (!parse_u32(argv[++index], limits.instruction_budget)) {
                std::fprintf(stderr, "error: --budget expects a non-negative integer\n");
                return 2;
            }
        } else if (option == "--depth" && index + 1 < argc) {
            if (!parse_u32(argv[++index], limits.call_depth) || limits.call_depth == 0) {
                std::fprintf(stderr, "error: --depth expects a positive integer\n");
                return 2;
            }
        } else {
            std::fprintf(stderr, "error: unknown run option '%s'\n", argv[index]);
            return 2;
        }
    }

    HostRegistry hosts;
    register_demo_hosts(hosts);
    LoadedProgram loaded = load_program(path, hosts);
    if (!loaded.ok) {
        print_diagnostics(path, loaded.diagnostics);
        std::fprintf(stderr, "error: %s\n", loaded.error.c_str());
        return 1;
    }

    const Function* entry = loaded.program.find(entry_name);
    if (entry == nullptr) {
        std::fprintf(stderr, "error: entry function '%s' not found\n", entry_name.c_str());
        return 1;
    }
    if (raw_arguments.size() != entry->parameters.size()) {
        std::fprintf(stderr, "error: entry '%s' expects %zu argument(s), found %zu\n", entry_name.c_str(),
                     entry->parameters.size(), raw_arguments.size());
        return 1;
    }

    std::vector<Value> arguments;
    arguments.reserve(raw_arguments.size());
    for (usize index = 0; index < raw_arguments.size(); ++index) {
        Value value;
        std::string error;
        if (!append_argument(loaded.program, raw_arguments[index], entry->parameters[index], value, error)) {
            std::fprintf(stderr, "error: %s\n", error.c_str());
            return 1;
        }
        arguments.push_back(value);
    }

    auto program = std::make_shared<Program>(std::move(loaded.program));
    VM vm(program, hosts);
    const RunResult result = vm.run(entry_name, arguments, limits);
    if (!result.ok()) {
        std::fprintf(stderr, "error: %s: %s\n", run_status_name(result.status), result.error.c_str());
        std::printf("instructions: %u\n", result.instructions);
        return 1;
    }
    std::printf("result: %s\n", value_to_string(result.value, program->strings).c_str());
    std::printf("instructions: %u\n", result.instructions);
    return 0;
}

int command_disasm(int argc, char** argv) {
    if (argc != 3) {
        print_usage();
        return 2;
    }
    HostRegistry hosts;
    register_demo_hosts(hosts);
    LoadedProgram loaded = load_program(argv[2], hosts);
    if (!loaded.ok) {
        print_diagnostics(argv[2], loaded.diagnostics);
        std::fprintf(stderr, "error: %s\n", loaded.error.c_str());
        return 1;
    }
    std::fputs(disassemble_program(loaded.program).c_str(), stdout);
    return 0;
}

int command_verify(int argc, char** argv) {
    if (argc != 3) {
        print_usage();
        return 2;
    }
    HostRegistry hosts;
    register_demo_hosts(hosts);
    LoadedProgram loaded = load_program(argv[2], hosts);
    if (!loaded.ok) {
        print_diagnostics(argv[2], loaded.diagnostics);
        std::fprintf(stderr, "error: %s\n", loaded.error.c_str());
        return 1;
    }
    std::string error;
    if (!verify_program(loaded.program, error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }
    usize instruction_count = 0;
    for (const Function& function : loaded.program.functions) {
        instruction_count += function.code.size();
    }
    std::printf("ok: %zu function(s), %zu instruction(s)\n", loaded.program.functions.size(),
                instruction_count);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage();
        return 2;
    }
    const std::string_view command = argv[1];
    if (command == "compile") {
        return command_compile(argc, argv);
    }
    if (command == "run") {
        return command_run(argc, argv);
    }
    if (command == "disasm" || command == "disassemble") {
        return command_disasm(argc, argv);
    }
    if (command == "verify") {
        return command_verify(argc, argv);
    }
    if (command == "help" || command == "--help" || command == "-h") {
        print_usage();
        return 0;
    }
    std::fprintf(stderr, "error: unknown command '%s'\n", argv[1]);
    print_usage();
    return 2;
}
