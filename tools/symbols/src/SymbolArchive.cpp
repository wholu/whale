#include "whale/symbols/SymbolArchive.h"

#include "whale/core/AtomicFile.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "whale/symbols/BuildId.h"
#include "whale/symbols/CrashReport.h"
#include "whale/symbols/PdbExtract.h"

namespace whale::symbols {
namespace {

namespace fs = std::filesystem;

[[nodiscard]] std::string utc_timestamp_now() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &seconds);
#else
    gmtime_r(&seconds, &utc);
#endif
    std::array<char, 32> buffer{};
    std::strftime(buffer.data(), buffer.size(), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return std::string(buffer.data());
}

[[nodiscard]] std::string sanitize_component(std::string_view value) {
    std::string result;
    result.reserve(value.size());
    for (const char character : value) {
        const bool safe = (character >= 'a' && character <= 'z') ||
                          (character >= 'A' && character <= 'Z') ||
                          (character >= '0' && character <= '9') || character == '-' ||
                          character == '_' || character == '.';
        result.push_back(safe ? character : '_');
    }
    if (result.empty()) {
        result = "symbols";
    }
    return result;
}

[[nodiscard]] std::string file_stem(std::string_view path) {
    std::string name = std::string(path);
    std::replace(name.begin(), name.end(), '\\', '/');
    const usize slash = name.rfind('/');
    if (slash != std::string::npos) {
        name.erase(0, slash + 1);
    }
    const usize dot = name.rfind('.');
    if (dot != std::string::npos) {
        name.erase(dot);
    }
    return name;
}

[[nodiscard]] std::string file_name(std::string_view path) {
    std::string name = std::string(path);
    std::replace(name.begin(), name.end(), '\\', '/');
    const usize slash = name.rfind('/');
    return slash == std::string::npos ? name : name.substr(slash + 1);
}

// One module contributes at least a `module.<n>.name\t<value>\n` line. Using
// that floor keeps a hostile `module.count` from driving a loop over billions
// of missing map keys.
inline constexpr u64 kMinModuleRecordBytes = 16;
inline constexpr u32 kMaxArchiveModules = 1u << 20;

[[nodiscard]] bool parse_u32(std::string_view text, u32& value) {
    if (text.empty()) {
        return false;
    }
    u32 parsed = 0;
    const auto [end, code] = std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (code != std::errc() || end != text.data() + text.size()) {
        return false;
    }
    value = parsed;
    return true;
}

// index.tsv may name a build directory. Accept exactly one portable path
// component so a crafted index cannot point the archive writer outside the
// archive root.
[[nodiscard]] bool is_safe_directory_component(std::string_view value) {
    if (value.empty() || value == "." || value == ".." || value.size() > 255) {
        return false;
    }
    for (const char character : value) {
        const bool safe = (character >= 'a' && character <= 'z') ||
                          (character >= 'A' && character <= 'Z') ||
                          (character >= '0' && character <= '9') || character == '-' ||
                          character == '_' || character == '.';
        if (!safe) {
            return false;
        }
    }
    return value.back() != '.' && value.back() != ' ';
}

[[nodiscard]] bool is_contained(const fs::path& base, const fs::path& candidate) {
    const fs::path relative = candidate.lexically_relative(base);
    if (relative.empty() || relative.is_absolute()) {
        return false;
    }
    for (const fs::path& component : relative) {
        if (component == "..") {
            return false;
        }
    }
    return true;
}

[[nodiscard]] char lower_char(char value) {
    return value >= 'A' && value <= 'Z' ? static_cast<char>(value - 'A' + 'a') : value;
}

[[nodiscard]] std::string lower_ascii(std::string_view value) {
    std::string result;
    result.reserve(value.size());
    for (const char character : value) {
        result.push_back(lower_char(character));
    }
    return result;
}

[[nodiscard]] bool module_matches(std::string_view left, std::string_view right) {
    return lower_ascii(file_stem(left)) == lower_ascii(file_stem(right));
}

[[nodiscard]] bool read_file(const fs::path& path, std::string& text, std::string& error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        error = "failed to open " + path.string();
        return false;
    }
    text.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return true;
}

[[nodiscard]] bool write_file_atomic(const fs::path& path,
                                     std::string_view text,
                                     std::string& error) {
    return whale::core::write_file_atomic(
        path, std::span<const u8>(reinterpret_cast<const u8*>(text.data()), text.size()), &error);
}

[[nodiscard]] std::vector<std::pair<std::string, std::string>> read_index(
    const fs::path& archive) {
    std::vector<std::pair<std::string, std::string>> entries;
    std::string text;
    std::string ignored;
    if (!read_file(archive / "index.tsv", text, ignored)) {
        return entries;
    }
    usize position = 0;
    while (position < text.size()) {
        const usize newline = text.find('\n', position);
        std::string_view line = std::string_view(text).substr(
            position,
            newline == std::string_view::npos ? std::string_view::npos : newline - position);
        position = newline == std::string_view::npos ? text.size() : newline + 1;
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        const usize tab = line.find('\t');
        if (tab == std::string_view::npos) {
            continue;
        }
        entries.emplace_back(std::string(line.substr(0, tab)), std::string(line.substr(tab + 1)));
    }
    return entries;
}

[[nodiscard]] bool write_index(const fs::path& archive,
                               std::vector<std::pair<std::string, std::string>> entries,
                               std::string& error) {
    std::sort(entries.begin(), entries.end());
    std::string text;
    for (const auto& [build_id, directory] : entries) {
        text += build_id;
        text += '\t';
        text += directory;
        text += '\n';
    }
    return write_file_atomic(archive / "index.tsv", text, error);
}

[[nodiscard]] fs::path safe_build_component(const fs::path& archive, const std::string& build_id) {
    std::string component = sanitize_component(build_id);
    if (!is_safe_directory_component(component)) {
        // sanitize_component keeps '.', so an id such as ".." would otherwise
        // resolve to the archive's parent.
        component = "symbols";
    }
    const fs::path candidate = archive / component;
    if (!is_contained(archive, candidate)) {
        return archive / "symbols";
    }
    return candidate;
}

[[nodiscard]] fs::path build_directory(const fs::path& archive, const std::string& build_id) {
    const fs::path fallback = safe_build_component(archive, build_id);
    const auto entries = read_index(archive);
    for (const auto& [archived_id, directory] : entries) {
        if (archived_id != build_id) {
            continue;
        }
        if (!is_safe_directory_component(directory)) {
            break;
        }
        const fs::path candidate = archive / directory;
        if (!is_contained(archive, candidate)) {
            break;
        }
        return candidate;
    }
    return fallback;
}

[[nodiscard]] bool read_manifest(const fs::path& path, ArchiveBuild& build) {
    std::string text;
    std::string ignored;
    if (!read_file(path, text, ignored)) {
        return false;
    }
    std::map<std::string, std::string> fields;
    usize position = 0;
    while (position < text.size()) {
        const usize newline = text.find('\n', position);
        std::string_view line = std::string_view(text).substr(
            position,
            newline == std::string_view::npos ? std::string_view::npos : newline - position);
        position = newline == std::string_view::npos ? text.size() : newline + 1;
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        const usize tab = line.find('\t');
        if (tab == std::string_view::npos) {
            continue;
        }
        fields.emplace(std::string(line.substr(0, tab)), std::string(line.substr(tab + 1)));
    }
    build = {};
    build.build_id = fields["build_id"];
    build.build_commit = fields["build_commit"];
    build.created_utc = fields["created_utc"];
    u32 count = 0;
    if (const auto iterator = fields.find("module.count"); iterator != fields.end()) {
        // A malformed count is not a reason to grow the map; treat it as zero
        // and let the rest of the manifest stand on its own.
        (void)parse_u32(iterator->second, count);
    }
    const u64 record_cap = text.size() / kMinModuleRecordBytes;
    const u64 cap = std::min<u64>(record_cap, kMaxArchiveModules);
    if (count > cap) {
        return false;
    }
    const auto field = [&fields](const std::string& key) -> const std::string& {
        static const std::string empty;
        const auto iterator = fields.find(key);
        return iterator == fields.end() ? empty : iterator->second;
    };
    for (u32 index = 0; index < count; ++index) {
        const std::string prefix = "module." + std::to_string(index) + ".";
        ArchiveModule module;
        module.name = field(prefix + "name");
        module.symbol_id = field(prefix + "symbol_id");
        module.symbol_table = field(prefix + "symbol_table");
        module.raw = field(prefix + "raw");
        if (const auto iterator = fields.find(prefix + "functions"); iterator != fields.end()) {
            (void)parse_u32(iterator->second, module.functions);
        }
        if (const auto iterator = fields.find(prefix + "lines"); iterator != fields.end()) {
            (void)parse_u32(iterator->second, module.lines);
        }
        if (!module.name.empty()) {
            build.modules.push_back(std::move(module));
        }
    }
    return !build.build_id.empty();
}

[[nodiscard]] bool write_manifest(const fs::path& path,
                                  const ArchiveBuild& build,
                                  std::string& error) {
    std::string text;
    text += "schema\t1\n";
    text += "build_id\t" + build.build_id + "\n";
    text += "build_commit\t" + build.build_commit + "\n";
    text += "created_utc\t" + build.created_utc + "\n";
    text += "module.count\t" + std::to_string(build.modules.size()) + "\n";
    for (usize index = 0; index < build.modules.size(); ++index) {
        const ArchiveModule& module = build.modules[index];
        const std::string prefix = "module." + std::to_string(index) + ".";
        text += prefix + "name\t" + module.name + "\n";
        text += prefix + "symbol_id\t" + module.symbol_id + "\n";
        text += prefix + "symbol_table\t" + module.symbol_table + "\n";
        text += prefix + "raw\t" + module.raw + "\n";
        text += prefix + "functions\t" + std::to_string(module.functions) + "\n";
        text += prefix + "lines\t" + std::to_string(module.lines) + "\n";
    }
    return write_file_atomic(path, text, error);
}

[[nodiscard]] std::string content_id_of_file(const fs::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> bytes(static_cast<usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), size);
    }
    return content_id(bytes);
}

[[nodiscard]] std::string symbol_identity(const UploadOptions& options) {
    if (!options.pdb.empty()) {
        std::string identity;
        std::string ignored;
        if (read_pdb_identity(options.pdbutil, options.pdb.string(), identity, ignored)) {
            return identity;
        }
    }
    const fs::path source = !options.raw.empty() ? options.raw
                                                 : (!options.pdb.empty() ? options.pdb : options.map);
    if (source.empty()) {
        return {};
    }
    NativeBuildId native;
    std::string ignored;
    if (read_native_build_id(source.string(), native, ignored)) {
        return native.kind + ":" + native.value;
    }
    return "content:" + content_id_of_file(source);
}

[[nodiscard]] bool load_table(const fs::path& path, SymbolTable& table, std::string& error) {
    std::string text;
    if (!read_file(path, text, error)) {
        return false;
    }
    return read_symbol_table(text, table, error);
}

} // namespace

std::filesystem::path find_build_directory(const std::filesystem::path& archive,
                                           const std::string& build_id) {
    std::error_code code;
    const fs::path candidate = build_directory(archive, build_id);
    if (fs::is_directory(candidate, code)) {
        return candidate;
    }
    return {};
}

bool upload_symbols(const UploadOptions& options, UploadResult& result, std::string& error) {
    result = {};
    if (options.archive.empty()) {
        error = "archive directory is required";
        return false;
    }
    if (options.build_id.empty()) {
        error = "build id is required";
        return false;
    }
    if (options.module.empty()) {
        error = "module name is required";
        return false;
    }

    SymbolTable table;
    bool has_table = true;
    if (!options.map.empty()) {
        if (!load_table(options.map, table, error)) {
            return false;
        }
        for (SymbolLine& line : table.lines) {
            line.file = privatize_source_path(line.file, options.source_root.string());
        }
    } else if (!options.pdb.empty()) {
        PdbExtractOptions extract;
        extract.pdbutil = options.pdbutil;
        extract.pdb_path = options.pdb.string();
        extract.source_root = options.source_root.string();
        extract.demangle = options.demangle;
        if (!extract_pdb_symbols(extract, table, error)) {
            return false;
        }
    } else if (!options.raw.empty()) {
        has_table = false;
    } else {
        error = "one of --pdb, --map, or --raw is required";
        return false;
    }

    if (has_table) {
        table.module = options.module;
        table.build_id = options.build_id;
        table.symbol_id = symbol_identity(options);
        if (!normalize_symbol_table(table, error)) {
            return false;
        }
    }

    std::error_code code;
    fs::create_directories(options.archive, code);
    if (code) {
        error = "failed to create archive: " + code.message();
        return false;
    }

    fs::path directory = build_directory(options.archive, options.build_id);
    if (fs::is_directory(directory, code)) {
        ArchiveBuild probe;
        if (!read_manifest(directory / "manifest.tsv", probe) ||
            probe.build_id != options.build_id) {
            const std::string suffix =
                content_id(std::span<const u8>(
                    reinterpret_cast<const u8*>(options.build_id.data()),
                    options.build_id.size()))
                    .substr(0, 8);
            directory = options.archive / (sanitize_component(options.build_id) + "-" + suffix);
        }
    }
    code.clear();
    fs::create_directories(directory, code);
    if (code) {
        error = "failed to create build directory: " + code.message();
        return false;
    }

    ArchiveBuild build;
    const fs::path manifest_path = directory / "manifest.tsv";
    if (!read_manifest(manifest_path, build)) {
        build = {};
        build.build_id = options.build_id;
        build.build_commit = options.build_commit;
        build.created_utc =
            options.timestamp_utc.empty() ? utc_timestamp_now() : options.timestamp_utc;
    } else {
        build.build_id = options.build_id;
        if (!options.build_commit.empty()) {
            build.build_commit = options.build_commit;
        }
    }

    ArchiveModule module;
    module.name = options.module;
    module.symbol_id = has_table ? table.symbol_id : symbol_identity(options);
    module.functions = static_cast<u32>(table.functions.size());
    module.lines = static_cast<u32>(table.lines.size());

    if (has_table) {
        const fs::path table_path =
            directory / "tables" / (sanitize_component(options.module) + ".whalesym");
        const std::string text = write_symbol_table(table);
        if (!write_file_atomic(table_path, text, error)) {
            return false;
        }
        module.symbol_table = fs::relative(table_path, directory).generic_string();
    }

    if (!options.raw.empty()) {
        const fs::path raw_path =
            directory / "raw" / sanitize_component(file_name(options.raw.string()));
        std::string raw_text;
        if (!read_file(options.raw, raw_text, error)) {
            return false;
        }
        if (!write_file_atomic(raw_path, raw_text, error)) {
            return false;
        }
        module.raw = fs::relative(raw_path, directory).generic_string();
    } else if (options.keep_raw && !options.pdb.empty()) {
        const fs::path raw_path =
            directory / "raw" / sanitize_component(file_name(options.pdb.string()));
        std::string raw_text;
        if (!read_file(options.pdb, raw_text, error)) {
            return false;
        }
        if (!write_file_atomic(raw_path, raw_text, error)) {
            return false;
        }
        module.raw = fs::relative(raw_path, directory).generic_string();
    }

    const std::string relative_table = module.symbol_table;
    const std::string relative_raw = module.raw;
    const auto existing = std::find_if(
        build.modules.begin(), build.modules.end(),
        [&](const ArchiveModule& candidate) { return module_matches(candidate.name, module.name); });
    if (existing != build.modules.end()) {
        *existing = std::move(module);
    } else {
        build.modules.push_back(std::move(module));
    }
    std::sort(build.modules.begin(), build.modules.end(),
              [](const ArchiveModule& left, const ArchiveModule& right) {
                  return left.name < right.name;
              });

    if (!write_manifest(manifest_path, build, error)) {
        return false;
    }

    auto entries = read_index(options.archive);
    const std::string directory_name = directory.filename().string();
    std::erase_if(entries, [&](const auto& entry) {
        return entry.first == options.build_id || entry.second == directory_name;
    });
    entries.emplace_back(options.build_id, directory_name);
    if (!write_index(options.archive, std::move(entries), error)) {
        return false;
    }

    result.build_id = options.build_id;
    result.build_directory = directory.string();
    result.module = options.module;
    result.symbol_id = has_table ? table.symbol_id : symbol_identity(options);
    result.symbol_table = relative_table;
    result.raw_symbol = relative_raw;
    result.functions = static_cast<u32>(table.functions.size());
    result.lines = static_cast<u32>(table.lines.size());
    result.has_table = has_table;
    result.has_raw = !relative_raw.empty();
    return true;
}

bool list_archive(const std::filesystem::path& archive,
                  std::vector<ArchiveBuild>& builds,
                  std::string& error) {
    builds.clear();
    std::error_code code;
    if (!fs::is_directory(archive, code)) {
        error = "archive directory does not exist: " + archive.string();
        return false;
    }
    for (const auto& entry : fs::directory_iterator(archive, code)) {
        if (code) {
            error = "failed to read archive directory: " + code.message();
            return false;
        }
        if (!entry.is_directory()) {
            continue;
        }
        ArchiveBuild build;
        if (!read_manifest(entry.path() / "manifest.tsv", build)) {
            continue;
        }
        build.directory = entry.path().filename().string();
        builds.push_back(std::move(build));
    }
    if (code) {
        error = "failed to read archive directory: " + code.message();
        return false;
    }
    std::sort(builds.begin(), builds.end(), [](const ArchiveBuild& left, const ArchiveBuild& right) {
        return left.build_id < right.build_id;
    });
    return true;
}

bool verify_archive(const std::filesystem::path& archive,
                    std::vector<VerifyIssue>& issues,
                    std::string& error) {
    issues.clear();
    std::vector<ArchiveBuild> builds;
    if (!list_archive(archive, builds, error)) {
        return false;
    }
    for (const ArchiveBuild& build : builds) {
        const fs::path directory = archive / build.directory;
        for (const ArchiveModule& module : build.modules) {
            if (module.symbol_table.empty() || module.symbol_table == "-") {
                if (module.raw.empty()) {
                    issues.push_back({build.build_id, module.name,
                                      "module has neither a symbol table nor a raw symbol file"});
                }
                continue;
            }
            SymbolTable table;
            std::string table_error;
            if (!load_table(directory / module.symbol_table, table, table_error)) {
                issues.push_back({build.build_id, module.name, table_error});
                continue;
            }
            if (table.module != module.name) {
                issues.push_back({build.build_id, module.name,
                                  "table module name does not match the manifest"});
            }
            if (table.build_id != build.build_id) {
                issues.push_back({build.build_id, module.name,
                                  "table build id does not match the manifest"});
            }
            if (table.functions.size() != module.functions || table.lines.size() != module.lines) {
                issues.push_back({build.build_id, module.name, "manifest counts are stale"});
            }
        }
    }
    return true;
}

bool resolve_crash(const ResolveOptions& options,
                   ResolveResult& result,
                   std::string& error) {
    result = {};
    std::string report_text;
    if (!read_file(options.report, report_text, error)) {
        return false;
    }
    CrashReport report;
    if (!parse_crash_report(report_text, report, error)) {
        return false;
    }
    result.build_id = report.build_id;
    result.build_commit = report.build_commit;
    result.faulting_module = report.faulting_module;

    const fs::path directory = find_build_directory(options.archive, report.build_id);
    if (directory.empty()) {
        error = "no symbol archive for build id '" + report.build_id +
                "' (run: whale_symbols upload --build-id " + report.build_id + " ...)";
        return false;
    }

    u64 address = instruction_pointer(report);
    if (address == 0) {
        address = report.fault_address;
    }
    if (address == 0) {
        error = "crash report has no instruction pointer or fault address";
        return false;
    }

    const CrashModule* crash_module = find_module(report, address);
    std::string module_name = report.faulting_module;
    std::string module_path = report.faulting_module_path;
    u64 base = report.faulting_module_base;
    if (crash_module != nullptr && !crash_module->path.empty()) {
        module_path = crash_module->path;
        module_name = file_name(crash_module->path);
        base = crash_module->base != 0 ? crash_module->base : base;
    }
    if (module_name.empty()) {
        module_name = file_name(module_path);
    }
    if (base == 0) {
        error = "crash report has no module load base; rebuild the engine with crash base fields";
        return false;
    }
    if (address < base) {
        error = "crash address is below the module load base";
        return false;
    }

    ArchiveBuild build;
    if (!read_manifest(directory / "manifest.tsv", build)) {
        error = "symbol archive manifest is missing or unreadable for build id '" +
                report.build_id + "'";
        return false;
    }

    const ArchiveModule* archive_module = nullptr;
    for (const ArchiveModule& candidate : build.modules) {
        if ((!module_name.empty() && module_matches(candidate.name, module_name)) ||
            (!module_path.empty() && module_matches(candidate.name, module_path))) {
            archive_module = &candidate;
            break;
        }
    }
    if (archive_module == nullptr) {
        error = "build '" + report.build_id + "' has no symbols for module '" + module_name + "'";
        return false;
    }

    result.frame.module = archive_module->name;
    result.frame.base = base;
    result.frame.address = address;
    result.frame.rva = address - base;

    if (archive_module->symbol_table.empty() || archive_module->symbol_table == "-") {
        result.frame.reason =
            "only the raw symbol file is archived; use llvm-symbolizer/minidump-stackwalk";
        error.clear();
        return true;
    }

    SymbolTable table;
    if (!load_table(directory / archive_module->symbol_table, table, error)) {
        return false;
    }
    const SymbolLookup lookup = lookup_address(table, base, address);
    result.frame.has_function = lookup.has_function;
    result.frame.has_line = lookup.has_line;
    result.frame.function = lookup.function;
    result.frame.file = lookup.file;
    result.frame.line = lookup.line;
    result.frame.resolved = lookup.has_function || lookup.has_line;
    if (!result.frame.resolved) {
        result.frame.reason = "address is not covered by the archived line/procedure table";
    }
    return true;
}

} // namespace whale::symbols
