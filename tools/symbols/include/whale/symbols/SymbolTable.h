#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "whale/core/Config.h"

namespace whale::symbols {

// Portable, build-id keyed symbol table. It stores just enough information to
// turn a module-relative virtual address (RVA) into a function name and a
// source file/line. The format is line oriented so CI can diff it and support
// can inspect it without a debugger.
inline constexpr u32 kSymbolTableSchema = 1;
inline constexpr std::string_view kSymbolTableMagic = "WHALESYM";

struct SymbolLine {
    // Half-open range [begin, end) relative to the image base.
    u64 begin = 0;
    u64 end = 0;
    u32 line = 0;
    std::string file;
};

struct SymbolFunction {
    // Half-open range [begin, end). `end == 0` means the extent is unknown and
    // lookup falls back to the next function start.
    u64 begin = 0;
    u64 end = 0;
    std::string name;
};

struct SymbolTable {
    std::string module;
    std::string build_id;
    std::string symbol_id;
    u64 image_base = 0;
    std::vector<SymbolFunction> functions;
    std::vector<SymbolLine> lines;
};

struct SymbolLookup {
    bool found = false;
    bool has_function = false;
    bool has_line = false;
    u64 address = 0;
    u64 rva = 0;
    std::string module;
    std::string function;
    std::string file;
    u32 line = 0;
};

// Sorts and de-duplicates entries, then validates ranges. Returns false and
// fills `error` when the table is malformed (empty module, inverted range, ...).
[[nodiscard]] bool normalize_symbol_table(SymbolTable& table, std::string& error);

// Deterministic text serialization. Line order is address first; no timestamps
// or host names are written, so equal tables serialize to equal bytes.
[[nodiscard]] std::string write_symbol_table(const SymbolTable& table);

// Parses the text format. Unknown keys are rejected so schema drift fails
// loudly instead of silently dropping symbol data.
[[nodiscard]] bool read_symbol_table(std::string_view text,
                                     SymbolTable& table,
                                     std::string& error);

// Greatest function/line entry at or before `rva`. Function lookup uses the
// next function start as the implicit end so an address in a padding gap does
// not claim a far-away function. Line lookup is range based.
[[nodiscard]] SymbolLookup lookup_rva(const SymbolTable& table, u64 rva);

// Resolves a runtime address given the module load base. Returns `found=false`
// when the table has no entry covering the address.
[[nodiscard]] SymbolLookup lookup_address(const SymbolTable& table,
                                          u64 base,
                                          u64 address);

// Replaces absolute source paths with a stable, private form:
//   * paths under `source_root` become relative paths,
//   * other absolute paths keep only their last two components,
//   * user/home directory names are replaced with "<user>".
[[nodiscard]] std::string privatize_source_path(std::string_view path,
                                                std::string_view source_root);

} // namespace whale::symbols
