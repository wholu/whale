#pragma once

#include <span>
#include <string>
#include <string_view>

#include "whale/core/Config.h"

namespace whale::symbols {

// Native symbol identity used for de-duplication and for matching a module to
// its debug file:
//   * elf    - NT_GNU_BUILD_ID from a PT_NOTE segment,
//   * macho  - LC_UUID,
//   * pdb    - GUID + age from the PDB info stream (supplied as text),
//   * content- FNV-1a 128 of the symbol file when no native id exists.
struct NativeBuildId {
    std::string kind;
    std::string value;
};

// Reads ELF or Mach-O debug files. Falls back to a content id. `error` is only
// set for I/O failures; an unrecognized format still produces a content id.
[[nodiscard]] bool read_native_build_id(const std::string& path,
                                        NativeBuildId& id,
                                        std::string& error);

// Extracts GUID and age from `llvm-pdbutil dump -summary` output.
[[nodiscard]] bool parse_pdb_summary(std::string_view text,
                                     std::string& guid,
                                     u32& age);

[[nodiscard]] std::string content_id(std::span<const u8> bytes);

} // namespace whale::symbols
