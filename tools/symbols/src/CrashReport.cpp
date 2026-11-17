#include "whale/symbols/CrashReport.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale::symbols {
namespace {

[[nodiscard]] std::string_view trim(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
        text.remove_suffix(1);
    }
    return text;
}

[[nodiscard]] bool parse_hex(std::string_view text, u64& value) {
    text = trim(text);
    if (text.starts_with("0x") || text.starts_with("0X")) {
        text.remove_prefix(2);
    }
    if (text.empty()) {
        return false;
    }
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value, 16);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

// Splits a module line. Current format:
//   0x00007FF6... 0x00012000 0.1.0.0 C:/path/with spaces/app.exe
// Legacy format:
//   0.1.0.0 C:/path/with spaces/app.exe
[[nodiscard]] bool parse_module_line(std::string_view line, CrashModule& module) {
    line = trim(line);
    if (line.empty()) {
        return false;
    }
    const bool has_range = line.starts_with("0x") || line.starts_with("0X");
    if (has_range) {
        const usize first_space = line.find(' ');
        if (first_space == std::string_view::npos) {
            return false;
        }
        const std::string_view base_text = line.substr(0, first_space);
        line.remove_prefix(first_space + 1);
        line = trim(line);
        const usize second_space = line.find(' ');
        if (second_space == std::string_view::npos) {
            return false;
        }
        const std::string_view size_text = line.substr(0, second_space);
        line.remove_prefix(second_space + 1);
        if (!parse_hex(base_text, module.base) || !parse_hex(size_text, module.size)) {
            return false;
        }
    }
    line = trim(line);
    const usize version_space = line.find(' ');
    if (version_space == std::string_view::npos) {
        module.path = std::string(line);
        return !module.path.empty();
    }
    module.version = std::string(line.substr(0, version_space));
    if (module.version == "-") {
        module.version.clear();
    }
    module.path = std::string(trim(line.substr(version_space + 1)));
    return !module.path.empty();
}

[[nodiscard]] std::string basename_of(std::string_view path) {
    const usize slash = path.find_last_of("/\\");
    return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

[[nodiscard]] std::string shorten_path(std::string_view path) {
    std::string normalized(path);
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    while (normalized.size() > 1 && normalized.back() == '/') {
        normalized.pop_back();
    }
    const usize last = normalized.rfind('/');
    if (last == std::string::npos) {
        return normalized;
    }
    const usize previous = last == 0 ? std::string::npos : normalized.rfind('/', last - 1);
    return normalized.substr(previous == std::string::npos ? last + 1 : previous + 1);
}

[[nodiscard]] bool is_path_char(char character) {
    return character != ' ' && character != '\t' && character != '\r' && character != '\n' &&
           character != '"' && character != '\'' && character != ')' && character != ']' &&
           character != ';' && character != ',';
}

// Replaces C:\Users\Alice, /home/alice, and /Users/alice names.
[[nodiscard]] std::string redact_user_roots(std::string text) {
    static constexpr std::string_view kRoots[] = {
        "C:\\Users\\", "c:\\Users\\", "C:/Users/", "c:/Users/", "/home/", "/Users/"};
    for (const std::string_view root : kRoots) {
        usize position = 0;
        while ((position = text.find(root, position)) != std::string::npos) {
            const usize name_start = position + root.size();
            const usize name_end = text.find_first_of("\\/ \t\r\n\"", name_start);
            const usize effective_end = name_end == std::string::npos ? text.size() : name_end;
            if (effective_end > name_start &&
                text.substr(name_start, effective_end - name_start) != "<user>") {
                text.replace(name_start, effective_end - name_start, "<user>");
            }
            if (name_end == std::string::npos) {
                break;
            }
            position = name_start + 6;
        }
    }
    return text;
}

// Shortens absolute paths embedded in a free-form line. Keeps the final two
// components so the message remains useful without revealing the install root.
[[nodiscard]] std::string shorten_paths_in_line(std::string_view line) {
    std::string result;
    result.reserve(line.size());
    usize index = 0;
    while (index < line.size()) {
        const bool drive = index + 2 < line.size() && ((line[index] >= 'A' && line[index] <= 'Z') ||
                                                      (line[index] >= 'a' && line[index] <= 'z')) &&
                           line[index + 1] == ':' && (line[index + 2] == '\\' || line[index + 2] == '/');
        const bool posix_root = line[index] == '/' && index + 1 < line.size() &&
                                line[index + 1] != '/' &&
                                (index == 0 || line[index - 1] == ' ' || line[index - 1] == '\t' ||
                                 line[index - 1] == '(' || line[index - 1] == '=' ||
                                 line[index - 1] == '"' || line[index - 1] == '\'' );
        if (!drive && !posix_root) {
            result.push_back(line[index++]);
            continue;
        }
        usize end = index;
        while (end < line.size() && is_path_char(line[end])) {
            ++end;
        }
        if (end == index) {
            result.push_back(line[index++]);
            continue;
        }
        result += shorten_path(line.substr(index, end - index));
        index = end;
    }
    return result;
}

[[nodiscard]] std::string replace_tokens(std::string text, const std::vector<std::string>& tokens) {
    std::vector<std::string_view> ordered;
    ordered.reserve(tokens.size());
    for (const std::string& token : tokens) {
        if (token.size() >= 3) {
            ordered.push_back(token);
        }
    }
    std::sort(ordered.begin(), ordered.end(), [](std::string_view left, std::string_view right) {
        return left.size() > right.size();
    });
    for (const std::string_view token : ordered) {
        usize position = 0;
        while ((position = text.find(token, position)) != std::string::npos) {
            text.replace(position, token.size(), "<redacted>");
            position += 10;
        }
    }
    return text;
}

} // namespace

bool parse_crash_report(std::string_view text, CrashReport& report, std::string& error) {
    report = {};
    if (text.find("=== whale crash report ===") == std::string_view::npos) {
        error = "missing '=== whale crash report ===' header";
        return false;
    }

    enum class Section { Header, Registers, Modules, LogTail };
    Section section = Section::Header;

    usize position = 0;
    while (position < text.size()) {
        const usize newline = text.find('\n', position);
        std::string_view line = text.substr(
            position, newline == std::string_view::npos ? std::string_view::npos : newline - position);
        position = newline == std::string_view::npos ? text.size() : newline + 1;
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }

        if (line.starts_with("--- registers")) {
            section = Section::Registers;
            continue;
        }
        if (line.starts_with("--- modules")) {
            section = Section::Modules;
            continue;
        }
        if (line.starts_with("--- log tail")) {
            section = Section::LogTail;
            continue;
        }
        if (line.starts_with("=== end crash report")) {
            break;
        }

        switch (section) {
        case Section::Registers: {
            if (line.empty() || line == "unavailable") {
                continue;
            }
            const usize colon = line.find(':');
            if (colon == std::string_view::npos) {
                continue;
            }
            u64 value = 0;
            if (parse_hex(line.substr(colon + 1), value)) {
                report.registers.emplace_back(std::string(trim(line.substr(0, colon))), value);
            }
            continue;
        }
        case Section::Modules: {
            if (line.empty() || line == "unavailable") {
                continue;
            }
            CrashModule module;
            if (parse_module_line(line, module)) {
                report.modules.push_back(std::move(module));
            }
            continue;
        }
        case Section::LogTail:
            continue;
        case Section::Header:
            break;
        }

        const usize colon = line.find(':');
        if (colon == std::string_view::npos) {
            continue;
        }
        const std::string key(trim(line.substr(0, colon)));
        const std::string_view value = trim(line.substr(colon + 1));
        if (key == "timestamp_utc") {
            report.timestamp_utc = std::string(value);
        } else if (key == "application") {
            report.application = std::string(value);
        } else if (key == "version") {
            report.version = std::string(value);
        } else if (key == "build_id") {
            report.build_id = std::string(value);
        } else if (key == "build_commit") {
            report.build_commit = std::string(value);
        } else if (key == "platform") {
            report.platform = std::string(value);
        } else if (key == "crash_kind") {
            report.crash_kind = std::string(value);
        } else if (key == "exception") {
            report.exception_text = std::string(value);
        } else if (key == "fault_address") {
            (void)parse_hex(value, report.fault_address);
        } else if (key == "faulting_module_base") {
            (void)parse_hex(value, report.faulting_module_base);
        } else if (key == "faulting_module_size") {
            (void)parse_hex(value, report.faulting_module_size);
        } else if (key == "faulting_module") {
            report.faulting_module = std::string(value);
        } else if (key == "faulting_module_path") {
            report.faulting_module_path = std::string(value);
        } else if (key == "faulting_module_version") {
            report.faulting_module_version = std::string(value);
        }
    }

    if (report.build_id.empty()) {
        error = "crash report has no build_id";
        return false;
    }
    if (report.faulting_module.empty()) {
        report.faulting_module = basename_of(report.faulting_module_path);
    }
    // Synthesize a module entry from the dedicated faulting-module fields when
    // the module list is absent (common in hand-written or very old reports).
    if (report.modules.empty() && report.faulting_module_base != 0) {
        CrashModule module;
        module.base = report.faulting_module_base;
        module.size = report.faulting_module_size;
        module.version = report.faulting_module_version;
        module.path = report.faulting_module_path;
        report.modules.push_back(std::move(module));
    }
    return true;
}

u64 instruction_pointer(const CrashReport& report) {
    for (const auto& [name, value] : report.registers) {
        if (name == "rip" || name == "pc") {
            return value;
        }
    }
    return 0;
}

const CrashModule* find_module(const CrashReport& report, u64 address) {
    const CrashModule* best = nullptr;
    for (const CrashModule& module : report.modules) {
        if (module.size == 0 || address < module.base || address >= module.base + module.size) {
            continue;
        }
        if (best == nullptr || module.size < best->size) {
            best = &module;
        }
    }
    if (best != nullptr) {
        return best;
    }
    // Legacy report: module entries have no base/size. Match the dedicated
    // faulting-module fields by file name so the caller can still use the
    // recorded load base.
    for (const CrashModule& module : report.modules) {
        const usize slash = module.path.find_last_of("/\\");
        const std::string_view name =
            slash == std::string::npos ? std::string_view(module.path)
                                       : std::string_view(module.path).substr(slash + 1);
        if (!name.empty() && name == std::string_view(report.faulting_module)) {
            return &module;
        }
    }
    return nullptr;
}

std::string scrub_crash_report(std::string_view text, const ScrubOptions& options) {
    std::string result;
    result.reserve(text.size());
    usize position = 0;
    while (position < text.size()) {
        const usize newline = text.find('\n', position);
        std::string_view line = text.substr(
            position, newline == std::string_view::npos ? std::string_view::npos : newline - position);
        position = newline == std::string_view::npos ? text.size() : newline + 1;

        std::string output(line);
        const usize colon = output.find(':');
        const std::string key = colon == std::string::npos ? std::string() : std::string(trim(output.substr(0, colon)));
        if (key == "dump") {
            const usize value_start = colon + 1;
            const std::string value = std::string(trim(std::string_view(output).substr(value_start)));
            if (value != "not written" && value != "unavailable" && !value.empty()) {
                output = "dump: " + basename_of(value);
            }
        }

        output = redact_user_roots(std::move(output));
        if (options.redact_paths) {
            output = shorten_paths_in_line(output);
        }
        output = replace_tokens(std::move(output), options.tokens);
        result += output;
        if (newline != std::string_view::npos) {
            result.push_back('\n');
        }
    }
    return result;
}

} // namespace whale::symbols
