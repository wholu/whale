#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "whale/symbols/SymbolTable.h"

namespace whale::symbols {

// On-disk layout under the archive root:
//   index.tsv                      build_id -> directory
//   <dir>/manifest.tsv             build metadata and module list
//   <dir>/tables/<module>.whalesym   portable function/line table
//   <dir>/raw/<name>.pdb           optional raw symbol file (opt-in)
//
// The archive is a local directory; the tool performs no network I/O. Keys are
// the engine build id from the crash report, with the native ELF/Mach-O/PDB id
// recorded as metadata for de-duplication.
struct UploadOptions {
    std::filesystem::path archive;
    std::string build_id;
    std::string build_commit;
    std::string module;
    std::filesystem::path pdb;
    std::filesystem::path map;
    std::filesystem::path raw;
    std::filesystem::path source_root;
    std::string pdbutil;
    std::string timestamp_utc;
    bool keep_raw = false;
    bool demangle = true;
};

struct UploadResult {
    std::string build_id;
    std::string build_directory;
    std::string module;
    std::string symbol_id;
    std::string symbol_table;
    std::string raw_symbol;
    u32 functions = 0;
    u32 lines = 0;
    bool has_table = false;
    bool has_raw = false;
};

[[nodiscard]] bool upload_symbols(const UploadOptions& options,
                                  UploadResult& result,
                                  std::string& error);

struct ArchiveModule {
    std::string name;
    std::string symbol_id;
    std::string symbol_table;
    std::string raw;
    u32 functions = 0;
    u32 lines = 0;
};

struct ArchiveBuild {
    std::string build_id;
    std::string build_commit;
    std::string created_utc;
    std::string directory;
    std::vector<ArchiveModule> modules;
};

[[nodiscard]] bool list_archive(const std::filesystem::path& archive,
                               std::vector<ArchiveBuild>& builds,
                               std::string& error);

struct VerifyIssue {
    std::string build_id;
    std::string module;
    std::string message;
};

[[nodiscard]] bool verify_archive(const std::filesystem::path& archive,
                                  std::vector<VerifyIssue>& issues,
                                  std::string& error);

struct ResolveOptions {
    std::filesystem::path archive;
    std::filesystem::path report;
};

struct ResolvedFrame {
    bool resolved = false;
    bool has_function = false;
    bool has_line = false;
    std::string module;
    std::string function;
    std::string file;
    u32 line = 0;
    u64 base = 0;
    u64 address = 0;
    u64 rva = 0;
    std::string reason;
};

struct ResolveResult {
    std::string build_id;
    std::string build_commit;
    std::string faulting_module;
    ResolvedFrame frame;
};

[[nodiscard]] bool resolve_crash(const ResolveOptions& options,
                                ResolveResult& result,
                                std::string& error);

// Finds the directory that holds `build_id`, reading index.tsv. Returns an
// empty path when the build is not archived.
[[nodiscard]] std::filesystem::path find_build_directory(
    const std::filesystem::path& archive, const std::string& build_id);

} // namespace whale::symbols
