#include "whale/symbols/SymbolTable.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <format>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace whale::symbols {
namespace {

[[nodiscard]] std::string escape_field(std::string_view value) {
    std::string result;
    result.reserve(value.size());
    for (const char character : value) {
        switch (character) {
        case '\\': result += "\\\\"; break;
        case '\t': result += "\\t"; break;
        case '\n': result += "\\n"; break;
        case '\r': result += "\\r"; break;
        default: result.push_back(character); break;
        }
    }
    return result;
}

[[nodiscard]] bool unescape_field(std::string_view value, std::string& out) {
    out.clear();
    out.reserve(value.size());
    for (usize index = 0; index < value.size(); ++index) {
        if (value[index] != '\\') {
            out.push_back(value[index]);
            continue;
        }
        if (index + 1 >= value.size()) {
            return false;
        }
        switch (value[++index]) {
        case '\\': out.push_back('\\'); break;
        case 't': out.push_back('\t'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        default: return false;
        }
    }
    return true;
}

[[nodiscard]] bool parse_hex(std::string_view text, u64& value) {
    if (text.starts_with("0x") || text.starts_with("0X")) {
        text.remove_prefix(2);
    }
    if (text.empty()) {
        return false;
    }
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value, 16);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

[[nodiscard]] bool parse_u32(std::string_view text, u32& value) {
    u64 parsed = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), parsed, 10);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() ||
        parsed > std::numeric_limits<u32>::max()) {
        return false;
    }
    value = static_cast<u32>(parsed);
    return true;
}

[[nodiscard]] std::vector<std::string_view> split_tabs(std::string_view line) {
    std::vector<std::string_view> fields;
    usize start = 0;
    while (true) {
        const usize tab = line.find('\t', start);
        if (tab == std::string_view::npos) {
            fields.push_back(line.substr(start));
            break;
        }
        fields.push_back(line.substr(start, tab - start));
        start = tab + 1;
    }
    return fields;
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

[[nodiscard]] std::string normalize_slashes(std::string_view path) {
    std::string result(path);
    std::replace(result.begin(), result.end(), '\\', '/');
    return result;
}

[[nodiscard]] std::string strip_trailing_slash(std::string path) {
    while (path.size() > 1 && path.back() == '/') {
        path.pop_back();
    }
    return path;
}

[[nodiscard]] bool is_absolute_path(std::string_view path) {
    if (path.size() >= 2 && path[1] == ':') {
        return true;
    }
    return !path.empty() && path.front() == '/';
}

[[nodiscard]] std::string redact_user_segments(std::string path) {
    static constexpr std::array<std::string_view, 4> kRoots = {
        "/home/", "/Users/", "C:/Users/", "c:/Users/"};
    for (const std::string_view root : kRoots) {
        usize position = 0;
        while ((position = path.find(root, position)) != std::string::npos) {
            const usize name_start = position + root.size();
            const usize name_end = path.find('/', name_start);
            const usize effective_end = name_end == std::string::npos ? path.size() : name_end;
            if (effective_end > name_start &&
                path.substr(name_start, effective_end - name_start) != "<user>") {
                path.replace(name_start, effective_end - name_start, "<user>");
            }
            if (name_end == std::string::npos) {
                break;
            }
            position = name_start + 6;
        }
    }
    return path;
}

} // namespace

bool normalize_symbol_table(SymbolTable& table, std::string& error) {
    if (table.module.empty()) {
        error = "symbol table has no module name";
        return false;
    }
    if (table.build_id.empty()) {
        error = "symbol table has no build id";
        return false;
    }

    for (const SymbolFunction& function : table.functions) {
        if (!function.name.empty() && function.end != 0 && function.end <= function.begin) {
            error = std::format("function range 0x{:X}-0x{:X} is empty",
                                function.begin,
                                function.end);
            return false;
        }
    }
    std::erase_if(table.functions, [](const SymbolFunction& function) {
        return function.name.empty();
    });
    std::sort(table.functions.begin(), table.functions.end(),
              [](const SymbolFunction& left, const SymbolFunction& right) {
                  if (left.begin != right.begin) {
                      return left.begin < right.begin;
                  }
                  return left.name < right.name;
              });
    std::vector<SymbolFunction> functions;
    functions.reserve(table.functions.size());
    for (SymbolFunction& function : table.functions) {
        if (!functions.empty() && functions.back().begin == function.begin) {
            continue;
        }
        functions.push_back(std::move(function));
    }
    table.functions = std::move(functions);

    for (const SymbolLine& line : table.lines) {
        if (line.end <= line.begin) {
            error = std::format("line range 0x{:X}-0x{:X} is empty", line.begin, line.end);
            return false;
        }
        if (line.line == 0 || line.file.empty()) {
            error = "line entry has no file or line number";
            return false;
        }
    }
    std::sort(table.lines.begin(), table.lines.end(),
              [](const SymbolLine& left, const SymbolLine& right) {
                  if (left.begin != right.begin) {
                      return left.begin < right.begin;
                  }
                  if (left.end != right.end) {
                      return left.end < right.end;
                  }
                  if (left.file != right.file) {
                      return left.file < right.file;
                  }
                  return left.line < right.line;
              });
    std::vector<SymbolLine> lines;
    lines.reserve(table.lines.size());
    for (SymbolLine& line : table.lines) {
        if (!lines.empty() && lines.back().begin == line.begin && lines.back().end == line.end &&
            lines.back().file == line.file && lines.back().line == line.line) {
            continue;
        }
        lines.push_back(std::move(line));
    }
    table.lines = std::move(lines);
    return true;
}

std::string write_symbol_table(const SymbolTable& table) {
    std::string text;
    text += std::format("{} {}\n", kSymbolTableMagic, kSymbolTableSchema);
    text += std::format("module\t{}\n", escape_field(table.module));
    text += std::format("build_id\t{}\n", escape_field(table.build_id));
    text += std::format("symbol_id\t{}\n", escape_field(table.symbol_id));
    text += std::format("image_base\t0x{:016X}\n", table.image_base);
    text += std::format("functions\t{}\n", table.functions.size());
    for (const SymbolFunction& function : table.functions) {
        text += std::format("f\t0x{:016X}\t0x{:016X}\t{}\n",
                            function.begin,
                            function.end,
                            escape_field(function.name));
    }
    text += std::format("lines\t{}\n", table.lines.size());
    for (const SymbolLine& line : table.lines) {
        text += std::format("l\t0x{:016X}\t0x{:016X}\t{}\t{}\n",
                            line.begin,
                            line.end,
                            line.line,
                            escape_field(line.file));
    }
    return text;
}

bool read_symbol_table(std::string_view text, SymbolTable& table, std::string& error) {
    table = {};
    bool saw_functions = false;
    bool saw_lines = false;
    u32 expected_functions = 0;
    u32 expected_lines = 0;
    u64 seen_functions = 0;
    u64 seen_lines = 0;
    usize position = 0;

    auto next_line = [&]() -> std::string_view {
        if (position >= text.size()) {
            return {};
        }
        const usize end = text.find('\n', position);
        std::string_view line = text.substr(
            position, end == std::string_view::npos ? std::string_view::npos : end - position);
        position = end == std::string_view::npos ? text.size() : end + 1;
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        return line;
    };

    const std::string_view header = next_line();
    const std::string expected_header =
        std::format("{} {}", kSymbolTableMagic, kSymbolTableSchema);
    if (header != std::string_view(expected_header)) {
        error = "not an WHALESYM v1 table";
        return false;
    }

    while (position < text.size()) {
        const std::string_view line_view = next_line();
        if (line_view.empty()) {
            continue;
        }
        const std::vector<std::string_view> fields = split_tabs(line_view);
        const std::string_view key = fields.front();
        if (key == "module" && fields.size() == 2) {
            if (!unescape_field(fields[1], table.module)) {
                error = "invalid module escape"; return false;
            }
        } else if (key == "build_id" && fields.size() == 2) {
            if (!unescape_field(fields[1], table.build_id)) {
                error = "invalid build id escape"; return false;
            }
        } else if (key == "symbol_id" && fields.size() == 2) {
            if (!unescape_field(fields[1], table.symbol_id)) {
                error = "invalid symbol id escape"; return false;
            }
        } else if (key == "image_base" && fields.size() == 2) {
            if (!parse_hex(fields[1], table.image_base)) {
                error = "invalid image base"; return false;
            }
        } else if (key == "functions" && fields.size() == 2) {
            if (!parse_u32(fields[1], expected_functions)) {
                error = "invalid function count"; return false;
            }
            saw_functions = true;
        } else if (key == "lines" && fields.size() == 2) {
            if (!parse_u32(fields[1], expected_lines)) {
                error = "invalid line count"; return false;
            }
            saw_lines = true;
        } else if (key == "f" && fields.size() == 4) {
            SymbolFunction function;
            if (!parse_hex(fields[1], function.begin) || !parse_hex(fields[2], function.end)) {
                error = "invalid function range"; return false;
            }
            if (!unescape_field(fields[3], function.name)) {
                error = "invalid function name escape"; return false;
            }
            table.functions.push_back(std::move(function));
            ++seen_functions;
        } else if (key == "l" && fields.size() == 5) {
            SymbolLine line;
            u32 line_number = 0;
            if (!parse_hex(fields[1], line.begin) || !parse_hex(fields[2], line.end)) {
                error = "invalid line range"; return false;
            }
            if (!parse_u32(fields[3], line_number)) {
                error = "invalid line number"; return false;
            }
            line.line = line_number;
            if (!unescape_field(fields[4], line.file)) {
                error = "invalid file escape"; return false;
            }
            table.lines.push_back(std::move(line));
            ++seen_lines;
        } else {
            error = std::format("unknown or malformed WHALESYM field '{}'", key);
            return false;
        }
    }

    if (!saw_functions || !saw_lines) {
        error = "symbol table is missing a count header";
        return false;
    }
    if (seen_functions != expected_functions || seen_lines != expected_lines) {
        error = std::format("symbol table count mismatch (functions {}/{}, lines {}/{})",
                            seen_functions,
                            expected_functions,
                            seen_lines,
                            expected_lines);
        return false;
    }
    return normalize_symbol_table(table, error);
}

SymbolLookup lookup_rva(const SymbolTable& table, u64 rva) {
    SymbolLookup result;
    result.rva = rva;
    result.module = table.module;
    result.address = table.image_base + rva;

    if (!table.functions.empty()) {
        const auto iterator = std::upper_bound(
            table.functions.begin(), table.functions.end(), rva,
            [](u64 value, const SymbolFunction& function) { return value < function.begin; });
        if (iterator != table.functions.begin()) {
            const SymbolFunction& candidate = *std::prev(iterator);
            if (candidate.end == 0 || rva < candidate.end) {
                result.has_function = true;
                result.function = candidate.name;
            }
        }
    }

    if (!table.lines.empty()) {
        auto iterator = std::upper_bound(
            table.lines.begin(), table.lines.end(), rva,
            [](u64 value, const SymbolLine& line) { return value < line.begin; });
        // Overlapping/inlined line records are rare. Walk back a bounded number
        // of entries so a nested inline range can still win.
        for (usize attempts = 0; iterator != table.lines.begin() && attempts < 16; ++attempts) {
            --iterator;
            if (rva >= iterator->begin && rva < iterator->end) {
                result.has_line = true;
                result.file = iterator->file;
                result.line = iterator->line;
                break;
            }
        }
    }

    result.found = result.has_function || result.has_line;
    return result;
}

SymbolLookup lookup_address(const SymbolTable& table, u64 base, u64 address) {
    if (address < base) {
        SymbolLookup result;
        result.address = address;
        result.module = table.module;
        return result;
    }
    SymbolLookup result = lookup_rva(table, address - base);
    result.address = address;
    return result;
}

std::string privatize_source_path(std::string_view path, std::string_view source_root) {
    const std::string normalized = normalize_slashes(path);
    const std::string root = strip_trailing_slash(normalize_slashes(source_root));
    if (!root.empty() && starts_with_ignore_case(normalized, root) &&
        (normalized.size() == root.size() || normalized[root.size()] == '/')) {
        std::string relative = normalized.substr(root.size());
        if (!relative.empty() && relative.front() == '/') {
            relative.erase(0, 1);
        }
        return redact_user_segments(relative.empty() ? std::string("<unknown>") : relative);
    }

    std::string shortened = redact_user_segments(normalized);
    if (is_absolute_path(shortened)) {
        const usize slash = shortened.rfind('/');
        if (slash != std::string::npos && slash > 0) {
            const usize previous = shortened.rfind('/', slash - 1);
            shortened = previous != std::string::npos ? shortened.substr(previous + 1)
                                                      : shortened.substr(slash + 1);
        }
    } else {
        while (shortened.starts_with("./")) {
            shortened.erase(0, 2);
        }
    }
    if (shortened.empty()) {
        shortened = "<unknown>";
    }
    return shortened;
}

} // namespace whale::symbols
