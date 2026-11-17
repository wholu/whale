#include "whale/symbols/PdbExtract.h"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "whale/symbols/BuildId.h"
#include "whale/symbols/RunCommand.h"

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#endif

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

[[nodiscard]] std::string normalize_slashes(std::string_view path) {
    std::string result(path);
    std::replace(result.begin(), result.end(), '\\', '/');
    return result;
}

[[nodiscard]] char lower_char(char value) {
    return value >= 'A' && value <= 'Z' ? static_cast<char>(value - 'A' + 'a') : value;
}

[[nodiscard]] bool starts_with_ignore_case(std::string_view text, std::string_view prefix) {
    if (text.size() < prefix.size()) {
        return false;
    }
    for (usize index = 0; index < prefix.size(); ++index) {
        if (lower_char(text[index]) != lower_char(prefix[index])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool is_under_root(std::string_view path, std::string_view root) {
    if (root.empty()) {
        return true;
    }
    const bool absolute =
        (path.size() >= 2 && path[1] == ':') || (!path.empty() && path.front() == '/');
    if (!absolute) {
        return true;
    }
    const std::string normalized_path = normalize_slashes(path);
    std::string normalized_root = normalize_slashes(root);
    while (!normalized_root.empty() && normalized_root.back() == '/') {
        normalized_root.pop_back();
    }
    return starts_with_ignore_case(normalized_path, normalized_root) &&
           (normalized_path.size() == normalized_root.size() ||
            normalized_path[normalized_root.size()] == '/');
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

[[nodiscard]] bool parse_decimal(std::string_view text, u64& value) {
    text = trim(text);
    if (text.empty()) {
        return false;
    }
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value, 10);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

// Line tables print "{section:04X}:{offset:08X}" (hex), while the symbol dump
// prints "{section:04X}:{offset}" with a decimal offset. Keep the two parsers
// separate so procedure addresses are not silently misread.
[[nodiscard]] bool parse_line_address(std::string_view text, u32& section, u64& offset) {
    const usize colon = text.find(':');
    if (colon == std::string_view::npos) {
        return false;
    }
    u64 section_value = 0;
    if (!parse_hex(text.substr(0, colon), section_value) ||
        !parse_hex(text.substr(colon + 1), offset)) {
        return false;
    }
    section = static_cast<u32>(section_value);
    return true;
}

[[nodiscard]] bool parse_symbol_address(std::string_view text, u32& section, u64& offset) {
    const usize colon = text.find(':');
    if (colon == std::string_view::npos) {
        return false;
    }
    u64 section_value = 0;
    if (!parse_hex(text.substr(0, colon), section_value) ||
        !parse_decimal(text.substr(colon + 1), offset)) {
        return false;
    }
    section = static_cast<u32>(section_value);
    return true;
}

[[nodiscard]] bool parse_section_headers(std::string_view output,
                                         std::map<u32, u64>& section_va) {
    usize position = 0;
    u32 current = 0;
    while (position < output.size()) {
        const usize newline = output.find('\n', position);
        std::string_view line = output.substr(
            position,
            newline == std::string_view::npos ? std::string_view::npos : newline - position);
        position = newline == std::string_view::npos ? output.size() : newline + 1;
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        const std::string_view trimmed = trim(line);
        const usize marker = trimmed.find("SECTION HEADER #");
        if (marker != std::string_view::npos) {
            u64 value = 0;
            if (parse_decimal(trimmed.substr(marker + 16), value)) {
                current = static_cast<u32>(value);
            }
            continue;
        }
        if (current != 0 && trimmed.ends_with("virtual address")) {
            u64 value = 0;
            std::string_view number = trimmed;
            number = number.substr(0, number.find(' '));
            if (parse_hex(number, value)) {
                section_va[current] = value;
            }
            current = 0;
        }
    }
    return !section_va.empty();
}

struct RawLine {
    u64 begin = 0;
    u64 end = 0;
    u32 line = 0;
    std::string file;
};

[[nodiscard]] bool parse_lines(std::string_view output,
                               const std::map<u32, u64>& section_va,
                               std::string_view source_root,
                               std::vector<RawLine>& lines) {
    usize position = 0;
    std::string current_file;
    u32 current_section = 0;
    u64 range_end = 0;
    std::vector<std::pair<u32, u64>> entries;
    bool saw_file = false;

    auto flush = [&]() {
        if (entries.empty()) {
            return;
        }
        std::sort(entries.begin(), entries.end(), [](const auto& left, const auto& right) {
            if (left.second != right.second) {
                return left.second < right.second;
            }
            return left.first < right.first;
        });
        const auto section = section_va.find(current_section);
        if (section == section_va.end() || !is_under_root(current_file, source_root)) {
            entries.clear();
            return;
        }
        for (usize index = 0; index < entries.size(); ++index) {
            const u64 offset = entries[index].second;
            const u64 next = index + 1 < entries.size() ? entries[index + 1].second
                                                        : range_end + 1;
            RawLine line;
            line.begin = section->second + offset;
            line.end = section->second + std::max(next, offset + 1);
            line.line = entries[index].first;
            line.file = privatize_source_path(current_file, source_root);
            lines.push_back(std::move(line));
        }
        entries.clear();
    };

    while (position < output.size()) {
        const usize newline = output.find('\n', position);
        std::string_view line = output.substr(
            position,
            newline == std::string_view::npos ? std::string_view::npos : newline - position);
        position = newline == std::string_view::npos ? output.size() : newline + 1;
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (line.empty()) {
            continue;
        }

        // A source file line begins at column zero and ends with (MD5: ...).
        if (line.front() != ' ' && line.front() != '\t') {
            const usize md5 = line.find(" (MD5:");
            if (md5 != std::string_view::npos) {
                flush();
                current_file = std::string(trim(line.substr(0, md5)));
                saw_file = true;
                continue;
            }
        }

        //  0001:00000000-000007E4, line/addr entries = 44
        const usize colon = line.find(':');
        if (colon != std::string_view::npos && line.find('-', colon) != std::string_view::npos &&
            line.find("line/addr entries") != std::string_view::npos) {
            flush();
            std::string_view range = trim(line);
            const usize dash = range.find('-');
            const usize comma = range.find(',');
            if (dash == std::string_view::npos || comma == std::string_view::npos) {
                continue;
            }
            u64 range_start = 0;
            if (!parse_line_address(range.substr(0, dash), current_section, range_start) ||
                !parse_hex(range.substr(dash + 1, comma - dash - 1), range_end)) {
                continue;
            }
            (void)range_start;
            continue;
        }

        //    78 00000000 !   79 00000032 !
        if (colon == std::string_view::npos && line.find('!') != std::string_view::npos) {
            std::string_view rest = line;
            while (!rest.empty()) {
                const usize bang = rest.find('!');
                if (bang == std::string_view::npos) {
                    break;
                }
                std::string_view entry = trim(rest.substr(0, bang));
                const usize space = entry.rfind(' ');
                if (space != std::string_view::npos) {
                    u64 line_number = 0;
                    u64 offset = 0;
                    if (parse_decimal(entry.substr(0, space), line_number) &&
                        parse_hex(entry.substr(space + 1), offset) &&
                        line_number > 0 && line_number <= 0xFFFFFFFFull) {
                        entries.emplace_back(static_cast<u32>(line_number), offset);
                    }
                }
                rest.remove_prefix(bang + 1);
            }
        }
    }
    flush();
    return saw_file && !lines.empty();
}

struct RawFunction {
    u64 begin = 0;
    u64 end = 0;
    std::string name;
};

[[nodiscard]] std::string clean_name(std::string text) {
    std::string result;
    result.reserve(text.size());
    bool previous_space = false;
    for (const char character : text) {
        const bool space = character == ' ' || character == '\t' || character == '\r' ||
                           character == '\n';
        if (space) {
            if (!previous_space && !result.empty()) {
                result.push_back(' ');
            }
            previous_space = true;
            continue;
        }
        previous_space = false;
        result.push_back(character);
    }
    while (!result.empty() && result.back() == ' ') {
        result.pop_back();
    }
    return result;
}

#if defined(_WIN32)
[[nodiscard]] std::string undecorate(std::string_view name) {
    if (!name.starts_with('?')) {
        return std::string(name);
    }
    std::vector<char> buffer(4096);
    const DWORD length = UnDecorateSymbolName(
        std::string(name).c_str(), buffer.data(), static_cast<DWORD>(buffer.size()), UNDNAME_COMPLETE);
    if (length == 0) {
        return std::string(name);
    }
    return std::string(buffer.data(), length);
}
#else
[[nodiscard]] std::string undecorate(std::string_view name) {
    return std::string(name);
}
#endif

[[nodiscard]] bool parse_functions(std::string_view output,
                                   const std::map<u32, u64>& section_va,
                                   bool demangle,
                                   std::vector<RawFunction>& functions) {
    usize position = 0;
    bool pending = false;
    std::string pending_text;

    while (position < output.size()) {
        const usize newline = output.find('\n', position);
        std::string_view line = output.substr(
            position,
            newline == std::string_view::npos ? std::string_view::npos : newline - position);
        position = newline == std::string_view::npos ? output.size() : newline + 1;
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        const std::string_view trimmed = trim(line);
        if (trimmed.find("S_GPROC32") != std::string_view::npos ||
            trimmed.find("S_LPROC32") != std::string_view::npos) {
            pending = true;
            pending_text = std::string(trimmed);
            continue;
        }
        if (!pending) {
            continue;
        }
        if (trimmed.find("addr = ") == std::string_view::npos) {
            // Wrapped symbol name or other record detail.
            if (!trimmed.empty()) {
                pending_text += " " + std::string(trimmed);
            }
            continue;
        }

        const usize tick = pending_text.find('`');
        const usize last_tick = pending_text.rfind('`');
        const usize addr_marker = trimmed.find("addr = ");
        const usize size_marker = trimmed.find("code size = ");
        if (tick != std::string::npos && last_tick != std::string::npos && last_tick > tick &&
            addr_marker != std::string::npos && size_marker != std::string::npos) {
            std::string name = clean_name(pending_text.substr(tick + 1, last_tick - tick - 1));
            if (demangle) {
                name = undecorate(name);
            }
            std::string_view address_text = trim(trimmed.substr(
                addr_marker + 7, size_marker - (addr_marker + 7)));
            while (!address_text.empty() &&
                   (address_text.back() == ',' || address_text.back() == ' ')) {
                address_text.remove_suffix(1);
            }
            std::string_view size_text = trim(trimmed.substr(size_marker + 12));
            while (!size_text.empty() &&
                   (size_text.back() == ',' || size_text.back() == ' ')) {
                size_text.remove_suffix(1);
            }
            u32 section = 0;
            u64 offset = 0;
            u64 code_size = 0;
            if (parse_symbol_address(address_text, section, offset) &&
                parse_decimal(size_text, code_size) && code_size > 0) {
                const auto found = section_va.find(section);
                if (found != section_va.end()) {
                    RawFunction function;
                    function.begin = found->second + offset;
                    function.end = function.begin + code_size;
                    function.name = std::move(name);
                    functions.push_back(std::move(function));
                }
            }
        }
        pending = false;
        pending_text.clear();
    }
    return !functions.empty();
}

[[nodiscard]] std::string command_name(const PdbExtractOptions& options) {
    return options.pdbutil.empty() ? std::string("llvm-pdbutil") : options.pdbutil;
}

} // namespace

bool read_pdb_identity(const std::string& pdbutil,
                       const std::string& pdb_path,
                       std::string& symbol_id,
                       std::string& error) {
    std::string output;
    const std::string tool = pdbutil.empty() ? std::string("llvm-pdbutil") : pdbutil;
    if (!run_process(tool, {"dump", "-summary", pdb_path}, output, error)) {
        return false;
    }
    std::string guid;
    u32 age = 0;
    if (!parse_pdb_summary(output, guid, age)) {
        error = "could not find GUID/Age in llvm-pdbutil summary";
        return false;
    }
    symbol_id = "pdb:" + guid + ":" + std::to_string(age);
    return true;
}

bool extract_pdb_symbols(const PdbExtractOptions& options,
                         SymbolTable& table,
                         std::string& error) {
    if (options.pdb_path.empty()) {
        error = "no PDB path supplied";
        return false;
    }
    const std::string tool = command_name(options);
    std::string section_output;
    if (!run_process(tool, {"dump", "-section-headers", options.pdb_path}, section_output, error)) {
        return false;
    }
    std::map<u32, u64> section_va;
    if (!parse_section_headers(section_output, section_va)) {
        error = "PDB has no readable section headers";
        return false;
    }

    std::string line_output;
    if (!run_process(tool, {"dump", "-l", options.pdb_path}, line_output, error)) {
        return false;
    }
    std::vector<RawLine> raw_lines;
    if (!parse_lines(line_output, section_va, options.source_root, raw_lines)) {
        error = options.source_root.empty()
                    ? "PDB has no line information"
                    : "PDB has no line information under source root " + options.source_root;
        return false;
    }

    std::string symbol_output;
    if (!run_process(tool, {"dump", "-symbols", options.pdb_path}, symbol_output, error)) {
        return false;
    }
    std::vector<RawFunction> raw_functions;
    (void)parse_functions(symbol_output, section_va, options.demangle, raw_functions);

    table.module.clear();
    table.build_id.clear();
    table.lines.reserve(raw_lines.size());
    for (RawLine& line : raw_lines) {
        SymbolLine symbol_line;
        symbol_line.begin = line.begin;
        symbol_line.end = line.end;
        symbol_line.line = line.line;
        symbol_line.file = std::move(line.file);
        table.lines.push_back(std::move(symbol_line));
    }

    // Keep functions that intersect a retained line range so the archive does
    // not carry the whole CRT when a source root is supplied. Without a source
    // root every procedure is retained.
    std::vector<std::pair<u64, u64>> ranges;
    if (!options.source_root.empty()) {
        ranges.reserve(table.lines.size());
        for (const SymbolLine& line : table.lines) {
            ranges.emplace_back(line.begin, line.end);
        }
        std::sort(ranges.begin(), ranges.end());
        std::vector<std::pair<u64, u64>> merged;
        for (const auto& range : ranges) {
            if (!merged.empty() && range.first <= merged.back().second) {
                merged.back().second = std::max(merged.back().second, range.second);
            } else {
                merged.emplace_back(range.first, range.second);
            }
        }
        ranges = std::move(merged);
    }
    for (RawFunction& function : raw_functions) {
        bool keep = ranges.empty();
        if (!keep) {
            const auto iterator = std::lower_bound(
                ranges.begin(), ranges.end(), function.begin,
                [](const std::pair<u64, u64>& range, u64 value) { return range.second <= value; });
            keep = iterator != ranges.end() && iterator->first < function.end;
        }
        if (!keep) {
            continue;
        }
        SymbolFunction symbol_function;
        symbol_function.begin = function.begin;
        symbol_function.end = function.end;
        symbol_function.name = std::move(function.name);
        table.functions.push_back(std::move(symbol_function));
    }
    return true;
}

} // namespace whale::symbols
