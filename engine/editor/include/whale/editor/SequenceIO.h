#pragma once

#include "whale/editor/Sequence.h"
#include "whale/core/FormatMagic.h"

#include <array>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::editor {

// Authoring format: versioned, deterministic JSON. Arrays are emitted sorted by tick so
// a save is byte-for-byte reproducible and diffs stay small.
inline constexpr std::string_view kSequenceJsonFormat = "whalesequence";

// Cooked format shared by runtime players. The header mirrors the scene cooked rules:
// magic, schema version, then little-endian fields; no authoring JSON is parsed at run
// time.
inline constexpr std::array<u8, 8> kSequenceCookedMagic =
    format::magic_bytes<8>(format::kSequenceCooked);
inline constexpr u16 kSequenceCookedVersion = 1;

[[nodiscard]] std::string save_sequence_json(const Sequence& sequence);
[[nodiscard]] bool load_sequence_json(Sequence& sequence, std::string_view json,
                                      std::string* error = nullptr);

[[nodiscard]] std::vector<u8> save_sequence_cooked(const Sequence& sequence);
[[nodiscard]] bool load_sequence_cooked(Sequence& sequence, std::span<const u8> data,
                                        std::string* error = nullptr);

[[nodiscard]] bool save_sequence_file(const Sequence& sequence,
                                      const std::filesystem::path& path,
                                      std::string* error = nullptr);
[[nodiscard]] bool load_sequence_file(Sequence& sequence, const std::filesystem::path& path,
                                      std::string* error = nullptr);
[[nodiscard]] bool save_sequence_cooked_file(const Sequence& sequence,
                                             const std::filesystem::path& path,
                                             std::string* error = nullptr);
[[nodiscard]] bool load_sequence_cooked_file(Sequence& sequence,
                                             const std::filesystem::path& path,
                                             std::string* error = nullptr);

} // namespace whale::editor
