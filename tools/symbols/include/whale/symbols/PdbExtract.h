#pragma once

#include <string>

#include "whale/symbols/SymbolTable.h"

namespace whale::symbols {

struct PdbExtractOptions {
    // Path to llvm-pdbutil. Empty means "llvm-pdbutil" on PATH.
    std::string pdbutil;
    std::string pdb_path;
    // Files under this directory keep relative paths and are the only source
    // files retained. Empty keeps every source file (privacy-reduced).
    std::string source_root;
    // Demangle MSVC names with DbgHelp::UnDecorateSymbolName when available.
    bool demangle = true;
};

// Extracts section headers, line tables, and procedure records from a PDB via
// llvm-pdbutil into the portable WHALESYM table. Requires an external helper at
// upload time only; resolution never shells out.
[[nodiscard]] bool extract_pdb_symbols(const PdbExtractOptions& options,
                                       SymbolTable& table,
                                       std::string& error);

// Parses PDB GUID + age from llvm-pdbutil summary output. Exposed for tests.
[[nodiscard]] bool read_pdb_identity(const std::string& pdbutil,
                                     const std::string& pdb_path,
                                     std::string& symbol_id,
                                     std::string& error);

} // namespace whale::symbols
