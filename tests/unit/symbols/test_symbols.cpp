#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "whale/symbols/BuildId.h"
#include "whale/symbols/CrashReport.h"
#include "whale/symbols/SymbolArchive.h"
#include "whale/symbols/SymbolTable.h"
#include "test_framework.h"

#if defined(_WIN32)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

using namespace whale;

namespace {

namespace fs = std::filesystem;

#if defined(WHALE_LLVM_PDBUTIL)
inline constexpr const char* kPdbUtil = WHALE_LLVM_PDBUTIL;
#else
inline constexpr const char* kPdbUtil = nullptr;
#endif

#if defined(WHALE_CRASH_HELPER_PATH)
inline constexpr const char* kCrashHelper = WHALE_CRASH_HELPER_PATH;
#else
inline constexpr const char* kCrashHelper = nullptr;
#endif

#if defined(WHALE_CRASH_HELPER_PDB)
inline constexpr const char* kCrashHelperPdb = WHALE_CRASH_HELPER_PDB;
#else
inline constexpr const char* kCrashHelperPdb = nullptr;
#endif

#if defined(WHALE_SOURCE_ROOT)
inline constexpr const char* kSourceRoot = WHALE_SOURCE_ROOT;
#else
inline constexpr const char* kSourceRoot = "";
#endif

#if defined(WHALE_SYMBOLS_CLI_PATH)
inline constexpr const char* kSymbolsCli = WHALE_SYMBOLS_CLI_PATH;
#else
inline constexpr const char* kSymbolsCli = nullptr;
#endif

[[nodiscard]] std::string native_path(const char* path) {
    // CMake injects forward-slash paths; native separators keep both cmd.exe and
    // CreateProcess argument parsing unambiguous.
    return fs::path(path).make_preferred().string();
}

#if defined(_WIN32)
[[nodiscard]] std::wstring to_wide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                         nullptr, 0);
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}

[[nodiscard]] int run_process(const std::string& command_line, bool quiet) {
    // std::system goes through cmd.exe, which mangles a quoted executable path
    // once the command also quotes arguments. Spawn the child directly instead
    // (same approach as tests/unit/diagnostics).
    std::wstring command = to_wide(command_line);

    // Inherit only the std handles this helper opens. Passing TRUE with no handle
    // list hands every inheritable handle in the test process (GPU, audio,
    // automation sockets) to the child; tools/symbols/src/RunCommand.cpp does the
    // same for llvm-pdbutil.
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    HANDLE null_input = INVALID_HANDLE_VALUE;
    HANDLE null_output = INVALID_HANDLE_VALUE;
    std::vector<u8> attribute_storage;
    DWORD flags = CREATE_NO_WINDOW;
    bool inherit_handles = false;
    if (quiet) {
        SECURITY_ATTRIBUTES attributes{};
        attributes.nLength = sizeof(attributes);
        attributes.bInheritHandle = TRUE;
        null_input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 &attributes, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        null_output = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  &attributes, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (null_input != INVALID_HANDLE_VALUE && null_output != INVALID_HANDLE_VALUE) {
            startup.StartupInfo.dwFlags |= STARTF_USESTDHANDLES;
            startup.StartupInfo.hStdInput = null_input;
            startup.StartupInfo.hStdOutput = null_output;
            startup.StartupInfo.hStdError = null_output;
            HANDLE inherited[2] = {null_input, null_output};
            SIZE_T attribute_size = 0;
            InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
            if (attribute_size != 0) {
                attribute_storage.assign(attribute_size, 0);
                auto* list =
                    reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_storage.data());
                if (InitializeProcThreadAttributeList(list, 1, 0, &attribute_size)) {
                    if (UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                                  inherited, sizeof(inherited), nullptr,
                                                  nullptr)) {
                        startup.lpAttributeList = list;
                        flags |= EXTENDED_STARTUPINFO_PRESENT;
                        inherit_handles = true;
                    } else {
                        DeleteProcThreadAttributeList(list);
                    }
                }
            }
            if (!inherit_handles) {
                // Attribute-list setup failed; fall back to the old inherit-all
                // path so the test still runs instead of silently losing output.
                inherit_handles = true;
            }
        }
    }

    PROCESS_INFORMATION process{};
    const BOOL started = CreateProcessW(nullptr,
                                        command.data(),
                                        nullptr,
                                        nullptr,
                                        inherit_handles ? TRUE : FALSE,
                                        flags,
                                        nullptr,
                                        nullptr,
                                        &startup.StartupInfo,
                                        &process);
    if (startup.lpAttributeList != nullptr) {
        DeleteProcThreadAttributeList(startup.lpAttributeList);
    }
    if (null_input != INVALID_HANDLE_VALUE) {
        CloseHandle(null_input);
    }
    if (null_output != INVALID_HANDLE_VALUE) {
        CloseHandle(null_output);
    }
    if (started == FALSE) {
        return -1;
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exit_code = 0;
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return static_cast<int>(exit_code);
}
#endif

[[nodiscard]] int run_cli(const std::string& arguments) {
#if defined(_WIN32)
    return run_process("\"" + native_path(kSymbolsCli) + "\" " + arguments, true);
#else
    const std::string command =
        "\"" + std::string(kSymbolsCli) + "\" " + arguments + " > /dev/null 2>&1";
    return std::system(command.c_str());
#endif
}

[[nodiscard]] fs::path make_temp_directory(std::string_view label) {
    static std::atomic<unsigned long long> counter{0};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path path = fs::temp_directory_path() /
                          ("whale_symbols_" + std::string(label) + "_" + std::to_string(stamp) + "_" +
                           std::to_string(counter.fetch_add(1)));
    std::error_code error;
    fs::remove_all(path, error);
    fs::create_directories(path, error);
    return path;
}

[[nodiscard]] std::string read_text(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

void write_text(const fs::path& path, std::string_view text) {
    std::error_code error;
    if (path.has_parent_path()) {
        fs::create_directories(path.parent_path(), error);
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
}

void put_u16(std::vector<u8>& bytes, usize offset, u16 value) {
    bytes[offset] = static_cast<u8>(value & 0xFF);
    bytes[offset + 1] = static_cast<u8>((value >> 8) & 0xFF);
}

void put_u32(std::vector<u8>& bytes, usize offset, u32 value) {
    for (usize index = 0; index < 4; ++index) {
        bytes[offset + index] = static_cast<u8>((value >> (index * 8)) & 0xFF);
    }
}

void put_u64(std::vector<u8>& bytes, usize offset, u64 value) {
    for (usize index = 0; index < 8; ++index) {
        bytes[offset + index] = static_cast<u8>((value >> (index * 8)) & 0xFF);
    }
}

[[nodiscard]] symbols::SymbolTable sample_table() {
    symbols::SymbolTable table;
    table.module = "game.exe";
    table.build_id = "1.2.3+abc123";
    table.symbol_id = "content:TEST";
    table.image_base = 0x140000000ull;
    table.functions = {
        {0x1000, 0x1100, "update_world"},
        {0x1100, 0x1200, "render_frame"},
    };
    table.lines = {
        {0x1000, 0x1080, 10, "src/game.cpp"},
        {0x1080, 0x1100, 42, "src/game.cpp"},
        {0x1100, 0x1200, 7, "src/render.cpp"},
    };
    return table;
}

[[nodiscard]] std::string sample_report() {
    return "=== whale crash report ===\n"
           "timestamp_utc: 2026-11-01T12:00:00Z\n"
           "application: game\n"
           "version: 1.2.3\n"
           "build_id: 1.2.3+abc123\n"
           "build_commit: abc123def456\n"
           "platform: windows-x64\n"
           "crash_kind: windows-seh\n"
           "exception: EXCEPTION_ACCESS_VIOLATION (0xC0000005)\n"
           "fault_address: 0x0000000000000000\n"
           "thread_id: 4242\n"
           "uptime_ms: 1234\n"
           "faulting_module: game.exe\n"
           "faulting_module_base: 0x00007FF600000000\n"
           "faulting_module_size: 0x0000000000012000\n"
           "faulting_module_path: C:/build/game.exe\n"
           "faulting_module_version: 1.2.3.0\n"
           "dump: C:/crashes/game-4242.dmp\n"
           "\n"
           "--- registers ---\n"
           "rip: 0x00007FF600001090\n"
           "rsp: 0x000000000014F000\n"
           "\n"
           "--- modules (2) ---\n"
           "  0x00007FF600000000 0x0000000000012000 1.2.3.0 C:/build/game.exe\n"
           "  0x00007FFFF0000000 0x0000000000100000 - C:/Windows/System32/ntdll.dll\n"
           "\n"
           "--- log tail (1 lines) ---\n"
           "  loaded C:/Users/Alice/Games/whale/assets/level.txt\n"
           "=== end crash report ===\n";
}

} // namespace

TEST_CASE(symbol_table_roundtrip_and_lookup) {
    symbols::SymbolTable table = sample_table();
    std::string error;
    REQUIRE(symbols::normalize_symbol_table(table, error));

    const std::string text = symbols::write_symbol_table(table);
    CHECK(text.starts_with("WHALESYM 1\n"));
    symbols::SymbolTable loaded;
    REQUIRE(symbols::read_symbol_table(text, loaded, error));
    CHECK(loaded.module == "game.exe");
    CHECK(loaded.build_id == "1.2.3+abc123");
    CHECK(loaded.functions.size() == 2);
    CHECK(loaded.lines.size() == 3);

    const symbols::SymbolLookup first = symbols::lookup_rva(loaded, 0x1010);
    CHECK(first.found);
    CHECK(first.has_function);
    CHECK(first.function == "update_world");
    CHECK(first.has_line);
    CHECK(first.file == "src/game.cpp");
    CHECK(first.line == 10);

    const symbols::SymbolLookup second = symbols::lookup_rva(loaded, 0x1090);
    CHECK(second.has_function);
    CHECK(second.function == "update_world");
    CHECK(second.line == 42);

    const symbols::SymbolLookup third =
        symbols::lookup_address(loaded, 0x140000000ull, 0x140001150ull);
    CHECK(third.has_function);
    CHECK(third.function == "render_frame");
    CHECK(third.line == 7);

    const symbols::SymbolLookup missing = symbols::lookup_rva(loaded, 0x2000);
    CHECK(!missing.found);
}

TEST_CASE(symbol_table_rejects_bad_counts) {
    std::string text = symbols::write_symbol_table(sample_table());
    const usize position = text.find("functions\t2");
    REQUIRE(position != std::string::npos);
    text.replace(position, 11, "functions\t3");
    symbols::SymbolTable table;
    std::string error;
    CHECK(!symbols::read_symbol_table(text, table, error));
    CHECK(!error.empty());
}

TEST_CASE(source_paths_are_privatized) {
    CHECK(symbols::privatize_source_path("C:\\Users\\Alice\\whale\\tests\\a.cpp",
                                         "C:\\Users\\Alice\\whale") == "tests/a.cpp");
    CHECK(symbols::privatize_source_path("D:\\Builds\\whale\\src\\x.cpp",
                                         "C:\\Users\\Alice\\whale") == "src/x.cpp");
    CHECK(symbols::privatize_source_path("/home/alice/secret/x.cpp", "") == "secret/x.cpp");
    CHECK(symbols::privatize_source_path("C:/Users/Alice/x.cpp", "") == "<user>/x.cpp");
    CHECK(symbols::privatize_source_path("src/game.cpp", "") == "src/game.cpp");
}

TEST_CASE(crash_report_parses_modules_and_scrubs_private_data) {
    symbols::CrashReport report;
    std::string error;
    REQUIRE(symbols::parse_crash_report(sample_report(), report, error));
    CHECK(report.build_id == "1.2.3+abc123");
    CHECK(report.faulting_module == "game.exe");
    CHECK(report.faulting_module_base == 0x00007FF600000000ull);
    CHECK(report.modules.size() == 2);
    CHECK(report.modules[0].base == 0x00007FF600000000ull);
    CHECK(report.modules[0].size == 0x12000);
    CHECK(symbols::instruction_pointer(report) == 0x00007FF600001090ull);
    const symbols::CrashModule* module =
        symbols::find_module(report, 0x00007FF600001090ull);
    REQUIRE(module != nullptr);
    CHECK(module->path == "C:/build/game.exe");

    symbols::ScrubOptions options;
    options.tokens = {"Alice", "ALICE-PC"};
    options.redact_paths = true;
    const std::string scrubbed = symbols::scrub_crash_report(sample_report(), options);
    CHECK(scrubbed.find("Alice") == std::string::npos);
    CHECK(scrubbed.find("level.txt") != std::string::npos);
    CHECK(scrubbed.find("game-4242.dmp") != std::string::npos);
    CHECK(scrubbed.find("C:/Users/Alice") == std::string::npos);
    CHECK(scrubbed.find("C:/crashes") == std::string::npos);
}

TEST_CASE(archive_upload_list_verify_and_resolve) {
    const fs::path root = make_temp_directory("archive");
    const fs::path archive = root / "symbols";
    const fs::path map = root / "game.whalesym";
    write_text(map, symbols::write_symbol_table(sample_table()));

    symbols::UploadOptions upload;
    upload.archive = archive;
    upload.build_id = "1.2.3+abc123";
    upload.build_commit = "abc123def456";
    upload.module = "game.exe";
    upload.map = map;
    upload.source_root = "C:/build";
    upload.timestamp_utc = "2026-11-01T00:00:00Z";

    symbols::UploadResult uploaded;
    std::string error;
    REQUIRE(symbols::upload_symbols(upload, uploaded, error));
    CHECK(uploaded.has_table);
    CHECK(uploaded.functions == 2);
    CHECK(uploaded.lines == 3);

    std::vector<symbols::ArchiveBuild> builds;
    REQUIRE(symbols::list_archive(archive, builds, error));
    REQUIRE(builds.size() == 1);
    CHECK(builds[0].build_id == "1.2.3+abc123");
    CHECK(builds[0].modules.size() == 1);

    std::vector<symbols::VerifyIssue> issues;
    REQUIRE(symbols::verify_archive(archive, issues, error));
    CHECK(issues.empty());

    // Re-upload is idempotent for the same fixed timestamp.
    const std::string manifest_before =
        read_text(uploaded.build_directory + "/manifest.tsv");
    REQUIRE(symbols::upload_symbols(upload, uploaded, error));
    CHECK(read_text(uploaded.build_directory + "/manifest.tsv") == manifest_before);

    const fs::path report_path = root / "crash.txt";
    write_text(report_path, sample_report());
    symbols::ResolveOptions resolve;
    resolve.archive = archive;
    resolve.report = report_path;
    symbols::ResolveResult resolved;
    REQUIRE(symbols::resolve_crash(resolve, resolved, error));
    CHECK(resolved.frame.resolved);
    CHECK(resolved.frame.has_function);
    CHECK(resolved.frame.function == "update_world");
    CHECK(resolved.frame.has_line);
    CHECK(resolved.frame.file == "src/game.cpp");
    CHECK(resolved.frame.line == 42);
    CHECK(resolved.frame.rva == 0x1090);
}

TEST_CASE(archive_missing_build_reports_actionable_error) {
    const fs::path root = make_temp_directory("missing");
    const fs::path report_path = root / "crash.txt";
    write_text(report_path, sample_report());
    symbols::ResolveOptions resolve;
    resolve.archive = root / "empty";
    resolve.report = report_path;
    symbols::ResolveResult resolved;
    std::string error;
    CHECK(!symbols::resolve_crash(resolve, resolved, error));
    CHECK(error.find("no symbol archive") != std::string::npos);
    CHECK(error.find("whale_symbols upload") != std::string::npos);
}

TEST_CASE(archive_rejects_an_unbounded_module_count) {
    const fs::path root = make_temp_directory("module-count");
    const fs::path archive = root / "symbols";
    const fs::path directory = archive / "build";
    write_text(directory / "manifest.tsv",
               "schema\t1\n"
               "build_id\t1.2.3+abc123\n"
               "build_commit\tabc123\n"
               "created_utc\t2026-11-01T00:00:00Z\n"
               "module.count\t4294967295\n");

    // The count claims billions of records while the file has none. The parser
    // must cap it by the bytes actually present instead of probing every key.
    std::vector<symbols::ArchiveBuild> builds;
    std::string error;
    REQUIRE(symbols::list_archive(archive, builds, error));
    CHECK(builds.empty());
    CHECK(symbols::find_build_directory(archive, "1.2.3+abc123").empty());

    // A count larger than the record budget but consistent fields is still
    // rejected before any module is accepted.
    write_text(directory / "manifest.tsv",
               "schema\t1\n"
               "build_id\t1.2.3+abc123\n"
               "module.count\t9999\n"
               "module.0.name\tgame.exe\n");
    builds.clear();
    REQUIRE(symbols::list_archive(archive, builds, error));
    CHECK(builds.empty());
}

TEST_CASE(archive_index_cannot_redirect_writes_outside_the_root) {
    const fs::path root = make_temp_directory("index-escape");
    const fs::path archive = root / "symbols";
    const fs::path map = root / "game.whalesym";
    write_text(map, symbols::write_symbol_table(sample_table()));
    write_text(archive / "index.tsv", "evil\t../escape\n");

    // The index names a directory above the archive. Resolution must fall back
    // to the sanitized build id rather than following the entry.
    CHECK(symbols::find_build_directory(archive, "evil").empty());

    symbols::UploadOptions upload;
    upload.archive = archive;
    upload.build_id = "evil";
    upload.build_commit = "abc123def456";
    upload.module = "game.exe";
    upload.map = map;
    upload.source_root = "C:/build";
    upload.timestamp_utc = "2026-11-01T00:00:00Z";

    symbols::UploadResult uploaded;
    std::string error;
    REQUIRE(symbols::upload_symbols(upload, uploaded, error));
    CHECK(!fs::exists(root / "escape"));
    CHECK(fs::exists(archive / "evil" / "manifest.tsv"));
    CHECK(uploaded.build_directory == (archive / "evil").string());

    // The sanitized fallback must be safe too: sanitize_component keeps '.', so
    // the id ".." would otherwise resolve to the archive's parent.
    const fs::path archive2 = root / "symbols2";
    symbols::UploadOptions dotted = upload;
    dotted.archive = archive2;
    dotted.build_id = "..";
    symbols::UploadResult dotted_result;
    REQUIRE(symbols::upload_symbols(dotted, dotted_result, error));
    CHECK(dotted_result.build_directory == (archive2 / "symbols").string());
    CHECK(fs::exists(archive2 / "symbols" / "manifest.tsv"));
    CHECK(!fs::exists(root / "manifest.tsv"));
}

TEST_CASE(native_build_id_reads_elf_and_macho) {
    const fs::path root = make_temp_directory("native-id");

    std::vector<u8> elf(0x200, 0);
    elf[0] = 0x7F;
    elf[1] = 'E';
    elf[2] = 'L';
    elf[3] = 'F';
    elf[4] = 2; // 64-bit
    elf[5] = 1; // little endian
    elf[6] = 1;
    put_u64(elf, 32, 64);      // e_phoff
    put_u16(elf, 54, 56);      // e_phentsize
    put_u16(elf, 56, 1);       // e_phnum
    put_u32(elf, 64 + 0, 4);   // PT_NOTE
    put_u64(elf, 64 + 8, 0x100);
    put_u64(elf, 64 + 32, 32); // p_filesz
    put_u32(elf, 0x100, 4);    // namesz "GNU\0"
    put_u32(elf, 0x104, 8);    // descsz
    put_u32(elf, 0x108, 3);    // NT_GNU_BUILD_ID
    std::memcpy(elf.data() + 0x10C, "GNU\0", 4);
    for (usize index = 0; index < 8; ++index) {
        elf[0x110 + index] = static_cast<u8>(index + 1);
    }
    const fs::path elf_path = root / "libgame.so";
    write_text(elf_path, std::string_view(reinterpret_cast<const char*>(elf.data()), elf.size()));

    symbols::NativeBuildId elf_id;
    std::string error;
    REQUIRE(symbols::read_native_build_id(elf_path.string(), elf_id, error));
    CHECK(elf_id.kind == "elf");
    CHECK(elf_id.value == "0102030405060708");

    std::vector<u8> macho(64, 0);
    put_u32(macho, 0, 0xFEEDFACF);
    put_u32(macho, 16, 1); // ncmds
    put_u32(macho, 20, 24);
    put_u32(macho, 32, 0x1B); // LC_UUID
    put_u32(macho, 36, 24);
    for (usize index = 0; index < 16; ++index) {
        macho[40 + index] = static_cast<u8>(0xA0 + index);
    }
    const fs::path macho_path = root / "game.dylib";
    write_text(macho_path,
               std::string_view(reinterpret_cast<const char*>(macho.data()), macho.size()));
    symbols::NativeBuildId macho_id;
    REQUIRE(symbols::read_native_build_id(macho_path.string(), macho_id, error));
    CHECK(macho_id.kind == "macho");
    CHECK(macho_id.value == "A0A1A2A3A4A5A6A7A8A9AAABACADAEAF");
}

TEST_CASE(symbols_cli_uploads_resolves_verifies_and_scrubs) {
    if (kSymbolsCli == nullptr) {
        test::report_skip("symbols_cli", "WHALE_SYMBOLS_CLI_PATH is not defined");
        return;
    }
    const fs::path root = make_temp_directory("cli");
    const fs::path archive = root / "symbols";
    const fs::path map = root / "game.whalesym";
    const fs::path report_path = root / "crash.txt";
    const fs::path scrubbed_path = root / "crash-share.txt";
    write_text(map, symbols::write_symbol_table(sample_table()));
    write_text(report_path, sample_report());

    const std::string common = "--archive \"" + archive.string() + "\"";
    CHECK(run_cli("upload " + common + " --build-id 1.2.3+abc123 --module game.exe --map \"" +
                  map.string() + "\" --timestamp 2026-11-01T00:00:00Z") == 0);
    CHECK(run_cli("list " + common) == 0);
    CHECK(run_cli("verify " + common) == 0);
    CHECK(run_cli("resolve " + common + " --report \"" + report_path.string() + "\"") == 0);
    CHECK(run_cli("scrub --report \"" + report_path.string() + "\" --redact-paths --output \"" +
                  scrubbed_path.string() + "\"") == 0);

    const std::string scrubbed = read_text(scrubbed_path);
    CHECK(!scrubbed.empty());
    CHECK(scrubbed.find("Alice") == std::string::npos);
    CHECK(scrubbed.find("level.txt") != std::string::npos);
}

TEST_CASE(crash_helper_pdb_resolves_to_function_and_line) {
    // Prefer the PDB next to the helper binary that actually runs. A shared
    // ccache can replay an object whose embedded kCrashHelperPdb points into a
    // different worktree, so the compile-time path is only a fallback.
    std::filesystem::path pdb_path;
    if (kCrashHelper != nullptr) {
        pdb_path = std::filesystem::path(kCrashHelper);
        pdb_path.replace_extension(".pdb");
    }
    if (!std::filesystem::exists(pdb_path) && kCrashHelperPdb != nullptr) {
        pdb_path = kCrashHelperPdb;
    }
    if (kCrashHelper == nullptr || kPdbUtil == nullptr || !std::filesystem::exists(pdb_path)) {
        test::report_skip("crash_helper_pdb", "PDB integration inputs are not available");
        return;
    }
    const fs::path root = make_temp_directory("pdb");
    const fs::path crashes = root / "crashes";
    std::error_code code;
    fs::create_directories(crashes, code);

#if defined(_WIN32)
    const char* mode = "seh";
#else
    const char* mode = "signal";
#endif
    // The helper writes reports into <dir>/crashes, so pass the parent and scan
    // the subdirectory (same contract as tests/unit/diagnostics).
    const std::string command = "\"" + native_path(kCrashHelper) + "\" --mode=" + mode +
                                " --dir=\"" + root.string() + "\" --quiet";
#if defined(_WIN32)
    const int status = run_process(command, true);
#else
    const int status = std::system(command.c_str());
#endif
    CHECK(status != 0);

    fs::path report_path;
    for (const auto& entry : fs::directory_iterator(crashes, code)) {
        if (entry.path().extension() == ".txt") {
            report_path = entry.path();
            break;
        }
    }
    REQUIRE(!report_path.empty());
    const std::string report_text = read_text(report_path);
    symbols::CrashReport parsed;
    std::string error;
    REQUIRE(symbols::parse_crash_report(report_text, parsed, error));
    REQUIRE(symbols::instruction_pointer(parsed) != 0);
    REQUIRE(parsed.faulting_module_base != 0);

    const fs::path archive = root / "symbols";
    symbols::UploadOptions upload;
    upload.archive = archive;
    upload.build_id = parsed.build_id;
    upload.build_commit = parsed.build_commit;
    upload.module = "whale_crash_helper.exe";
    upload.pdb = pdb_path.string();
    upload.source_root = kSourceRoot;
    upload.pdbutil = kPdbUtil;
    upload.timestamp_utc = "2026-11-01T00:00:00Z";

    symbols::UploadResult uploaded;
    const bool uploaded_ok = symbols::upload_symbols(upload, uploaded, error);
    if (!uploaded_ok) {
        std::printf("    symbol upload failed: %s\n", error.c_str());
    }
    REQUIRE(uploaded_ok);
    CHECK(uploaded.has_table);
    CHECK(uploaded.functions > 0);
    CHECK(uploaded.lines > 0);

    symbols::ResolveOptions resolve;
    resolve.archive = archive;
    resolve.report = report_path;
    symbols::ResolveResult resolved;
    REQUIRE(symbols::resolve_crash(resolve, resolved, error));
    CHECK(resolved.frame.resolved);
    CHECK(resolved.frame.has_line);
    CHECK(resolved.frame.file.find("crash_helper.cpp") != std::string::npos);
    CHECK(resolved.frame.line > 0);
    CHECK(resolved.frame.has_function);
    CHECK(resolved.frame.function.find("fault_now") != std::string::npos);
}
