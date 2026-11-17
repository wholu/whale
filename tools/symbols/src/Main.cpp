#include "whale/symbols/CrashReport.h"
#include "whale/symbols/SymbolArchive.h"
#include "whale/symbols/SymbolTable.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace whale;

void print_usage() {
    std::printf(
        "whale_symbols - build-id indexed symbol archive and crash resolver\n"
        "\n"
        "Usage:\n"
        "  whale_symbols upload --archive <dir> --build-id <id> --module <name>\n"
        "                     (--pdb <file.pdb> [--keep-raw] | --map <file.whalesym> | --raw <file>)\n"
        "                     [--commit <sha>] [--source-root <dir>] [--pdbutil <path>]\n"
        "                     [--timestamp <ISO-8601>] [--no-demangle] [--json]\n"
        "  whale_symbols resolve --archive <dir> --report <crash.txt> [--json]\n"
        "  whale_symbols list --archive <dir> [--json]\n"
        "  whale_symbols verify --archive <dir>\n"
        "  whale_symbols scrub --report <in.txt> [--output <out.txt>] [--redact-paths]\n"
        "                    [--redact <token>]... [--no-env]\n"
        "\n"
        "The archive is a local directory. No network I/O is performed and raw\n"
        "PDB/dSYM files are stored only with --keep-raw/--raw. Extracted tables\n"
        "contain relative source paths (or base names) and no user identifiers.\n");
}

[[nodiscard]] std::string json_escape(std::string_view text) {
    std::string result;
    result.reserve(text.size() + 2);
    result.push_back('"');
    for (const char character : text) {
        switch (character) {
        case '"': result += "\\\""; break;
        case '\\': result += "\\\\"; break;
        case '\n': result += "\\n"; break;
        case '\r': result += "\\r"; break;
        case '\t': result += "\\t"; break;
        default:
            if (static_cast<unsigned char>(character) < 0x20) {
                result += std::format("\\u{:04X}", static_cast<unsigned>(character));
            } else {
                result.push_back(character);
            }
            break;
        }
    }
    result.push_back('"');
    return result;
}

[[nodiscard]] bool parse_options(int argc,
                                 char** argv,
                                 std::map<std::string, std::vector<std::string>>& options,
                                 std::string& error) {
    for (int index = 2; index < argc; ++index) {
        std::string argument = argv[index];
        if (!argument.starts_with("--")) {
            error = "unexpected argument: " + argument;
            return false;
        }
        argument.erase(0, 2);
        std::string value;
        const usize equals = argument.find('=');
        if (equals != std::string::npos) {
            value = argument.substr(equals + 1);
            argument.erase(equals);
        } else if (index + 1 < argc && !std::string_view(argv[index + 1]).starts_with("--")) {
            value = argv[++index];
        }
        options[argument].push_back(value);
    }
    return true;
}

[[nodiscard]] std::string option(const std::map<std::string, std::vector<std::string>>& options,
                                 std::string_view name,
                                 std::string fallback = {}) {
    const auto iterator = options.find(std::string(name));
    if (iterator == options.end() || iterator->second.empty()) {
        return fallback;
    }
    return iterator->second.back();
}

[[nodiscard]] bool flag(const std::map<std::string, std::vector<std::string>>& options,
                        std::string_view name) {
    return options.contains(std::string(name));
}

[[nodiscard]] bool read_text_file(const fs::path& path, std::string& text, std::string& error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = "failed to open " + path.string();
        return false;
    }
    text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return true;
}

[[nodiscard]] bool write_text_file(const fs::path& path,
                                   std::string_view text,
                                   std::string& error) {
    std::error_code code;
    if (path.has_parent_path()) {
        fs::create_directories(path.parent_path(), code);
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        error = "failed to open " + path.string();
        return false;
    }
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!file) {
        error = "failed to write " + path.string();
        return false;
    }
    return true;
}

[[nodiscard]] std::vector<std::string> environment_tokens() {
    static constexpr const char* kNames[] = {
        "USERNAME", "USER", "USERPROFILE", "HOME", "COMPUTERNAME", "HOSTNAME"};
    std::vector<std::string> tokens;
    for (const char* name : kNames) {
#if defined(_WIN32)
        // The MSVC CRT marks getenv deprecated and the tools build with -Werror;
        // _dupenv_s is the endorsed replacement (same pattern as AppPaths.cpp).
        char* value = nullptr;
        std::size_t length = 0;
        if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) {
            continue;
        }
        const std::string text(value);
        std::free(value);
        if (text.size() >= 3) {
            tokens.emplace_back(text);
        }
#else
        const char* value = std::getenv(name);
        if (value != nullptr && std::string_view(value).size() >= 3) {
            tokens.emplace_back(value);
        }
#endif
    }
    return tokens;
}

int run_upload(const std::map<std::string, std::vector<std::string>>& options) {
    symbols::UploadOptions upload;
    upload.archive = option(options, "archive");
    upload.build_id = option(options, "build-id");
    upload.build_commit = option(options, "commit");
    upload.module = option(options, "module");
    upload.pdb = option(options, "pdb");
    upload.map = option(options, "map");
    upload.raw = option(options, "raw");
    upload.source_root = option(options, "source-root");
    upload.pdbutil = option(options, "pdbutil");
    upload.timestamp_utc = option(options, "timestamp");
    upload.keep_raw = flag(options, "keep-raw");
    upload.demangle = !flag(options, "no-demangle");

    if (upload.archive.empty() || upload.build_id.empty() || upload.module.empty()) {
        std::fprintf(stderr, "upload requires --archive, --build-id, and --module\n");
        return 1;
    }
    if (upload.pdb.empty() && upload.map.empty() && upload.raw.empty()) {
        std::fprintf(stderr, "upload requires --pdb, --map, or --raw\n");
        return 1;
    }

    symbols::UploadResult result;
    std::string error;
    if (!symbols::upload_symbols(upload, result, error)) {
        std::fprintf(stderr, "upload failed: %s\n", error.c_str());
        return 1;
    }

    if (flag(options, "json")) {
        std::printf(
            "{\"build_id\":%s,\"module\":%s,\"symbol_id\":%s,\"symbol_table\":%s,"
            "\"raw\":%s,\"functions\":%u,\"lines\":%u}\n",
            json_escape(result.build_id).c_str(),
            json_escape(result.module).c_str(),
            json_escape(result.symbol_id).c_str(),
            json_escape(result.symbol_table).c_str(),
            json_escape(result.raw_symbol).c_str(),
            result.functions,
            result.lines);
    } else {
        std::printf("archived %s for build %s\n", result.module.c_str(), result.build_id.c_str());
        std::printf("  directory:    %s\n", result.build_directory.c_str());
        std::printf("  symbol id:    %s\n", result.symbol_id.c_str());
        std::printf("  symbol table: %s\n",
                    result.has_table ? result.symbol_table.c_str() : "(raw only)");
        if (!result.raw_symbol.empty()) {
            std::printf("  raw symbols:  %s\n", result.raw_symbol.c_str());
        }
        std::printf("  functions:    %u\n  lines:        %u\n", result.functions, result.lines);
    }
    return 0;
}

int run_resolve(const std::map<std::string, std::vector<std::string>>& options) {
    symbols::ResolveOptions resolve;
    resolve.archive = option(options, "archive");
    resolve.report = option(options, "report");
    if (resolve.archive.empty() || resolve.report.empty()) {
        std::fprintf(stderr, "resolve requires --archive and --report\n");
        return 1;
    }
    symbols::ResolveResult result;
    std::string error;
    if (!symbols::resolve_crash(resolve, result, error)) {
        std::fprintf(stderr, "resolve failed: %s\n", error.c_str());
        return 1;
    }

    const symbols::ResolvedFrame& frame = result.frame;
    const bool resolved = frame.resolved;
    if (flag(options, "json")) {
        std::printf(
            "{\"build_id\":%s,\"module\":%s,\"resolved\":%s,\"function\":%s,"
            "\"file\":%s,\"line\":%u,\"address\":\"0x%016llX\",\"rva\":\"0x%016llX\","
            "\"reason\":%s}\n",
            json_escape(result.build_id).c_str(),
            json_escape(frame.module).c_str(),
            resolved ? "true" : "false",
            json_escape(frame.function).c_str(),
            json_escape(frame.file).c_str(),
            frame.line,
            static_cast<unsigned long long>(frame.address),
            static_cast<unsigned long long>(frame.rva),
            json_escape(frame.reason).c_str());
    } else {
        std::printf("build_id: %s\n", result.build_id.c_str());
        if (!result.build_commit.empty()) {
            std::printf("build_commit: %s\n", result.build_commit.c_str());
        }
        std::printf("module: %s\n", frame.module.c_str());
        std::printf("address: 0x%016llX (rva 0x%016llX)\n",
                    static_cast<unsigned long long>(frame.address),
                    static_cast<unsigned long long>(frame.rva));
        std::printf("function: %s\n",
                    frame.has_function ? frame.function.c_str() : "<unknown>");
        if (frame.has_line) {
            std::printf("location: %s:%u\n", frame.file.c_str(), frame.line);
        } else {
            std::printf("location: <unknown>\n");
        }
        if (!resolved && !frame.reason.empty()) {
            std::printf("note: %s\n", frame.reason.c_str());
        }
    }
    return resolved ? 0 : 2;
}

int run_list(const std::map<std::string, std::vector<std::string>>& options) {
    std::vector<symbols::ArchiveBuild> builds;
    std::string error;
    if (!symbols::list_archive(option(options, "archive"), builds, error)) {
        std::fprintf(stderr, "list failed: %s\n", error.c_str());
        return 1;
    }
    if (flag(options, "json")) {
        std::printf("[");
        for (usize index = 0; index < builds.size(); ++index) {
            const auto& build = builds[index];
            if (index != 0) {
                std::printf(",");
            }
            std::printf("{\"build_id\":%s,\"build_commit\":%s,\"created_utc\":%s,\"modules\":[",
                        json_escape(build.build_id).c_str(),
                        json_escape(build.build_commit).c_str(),
                        json_escape(build.created_utc).c_str());
            for (usize module_index = 0; module_index < build.modules.size(); ++module_index) {
                const auto& module = build.modules[module_index];
                if (module_index != 0) {
                    std::printf(",");
                }
                std::printf("{\"name\":%s,\"symbol_id\":%s,\"functions\":%u,\"lines\":%u,"
                            "\"has_raw\":%s}",
                            json_escape(module.name).c_str(),
                            json_escape(module.symbol_id).c_str(),
                            module.functions,
                            module.lines,
                            module.raw.empty() ? "false" : "true");
            }
            std::printf("]}");
        }
        std::printf("]\n");
        return 0;
    }
    for (const auto& build : builds) {
        std::printf("%s  (%s)\n", build.build_id.c_str(), build.created_utc.c_str());
        if (!build.build_commit.empty()) {
            std::printf("  commit: %s\n", build.build_commit.c_str());
        }
        for (const auto& module : build.modules) {
            std::printf("  %-32s %6u functions %8u lines%s\n",
                        module.name.c_str(),
                        module.functions,
                        module.lines,
                        module.raw.empty() ? "" : "  [raw]");
        }
    }
    return 0;
}

int run_verify(const std::map<std::string, std::vector<std::string>>& options) {
    std::vector<symbols::VerifyIssue> issues;
    std::string error;
    if (!symbols::verify_archive(option(options, "archive"), issues, error)) {
        std::fprintf(stderr, "verify failed: %s\n", error.c_str());
        return 1;
    }
    if (issues.empty()) {
        std::printf("archive OK\n");
        return 0;
    }
    for (const auto& issue : issues) {
        std::fprintf(stderr, "%s %s: %s\n",
                     issue.build_id.c_str(),
                     issue.module.c_str(),
                     issue.message.c_str());
    }
    return 1;
}

int run_scrub(const std::map<std::string, std::vector<std::string>>& options) {
    std::string text;
    std::string error;
    const std::string input = option(options, "report");
    if (input.empty() || !read_text_file(input, text, error)) {
        std::fprintf(stderr, "scrub failed: %s\n", error.empty() ? "no --report" : error.c_str());
        return 1;
    }
    symbols::ScrubOptions scrub;
    scrub.redact_paths = flag(options, "redact-paths");
    if (!flag(options, "no-env")) {
        scrub.tokens = environment_tokens();
    }
    if (const auto iterator = options.find("redact"); iterator != options.end()) {
        scrub.tokens.insert(scrub.tokens.end(), iterator->second.begin(), iterator->second.end());
    }
    const std::string scrubbed = symbols::scrub_crash_report(text, scrub);
    const std::string output = option(options, "output");
    if (output.empty()) {
        std::fwrite(scrubbed.data(), 1, scrubbed.size(), stdout);
        return 0;
    }
    if (!write_text_file(output, scrubbed, error)) {
        std::fprintf(stderr, "scrub failed: %s\n", error.c_str());
        return 1;
    }
    std::printf("wrote %s\n", output.c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage();
        return 1;
    }
    const std::string command = argv[1];
    if (command == "--help" || command == "-h" || command == "help") {
        print_usage();
        return 0;
    }

    std::map<std::string, std::vector<std::string>> options;
    std::string error;
    if (!parse_options(argc, argv, options, error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        return 1;
    }

    if (command == "upload") {
        return run_upload(options);
    }
    if (command == "resolve") {
        return run_resolve(options);
    }
    if (command == "list") {
        return run_list(options);
    }
    if (command == "verify") {
        return run_verify(options);
    }
    if (command == "scrub") {
        return run_scrub(options);
    }
    std::fprintf(stderr, "unknown command: %s\n", command.c_str());
    print_usage();
    return 1;
}
