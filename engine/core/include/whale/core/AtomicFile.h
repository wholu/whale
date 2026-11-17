#pragma once

// Atomic-file helpers shared by asset, save and world-content writers. The temporary file is
// written and flushed, then published with a replace-in-place primitive:
// MoveFileExW(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) on Windows and fsync + rename
// elsewhere. This removes the remove-then-rename crash window and the silently-lost write that a
// buffered ofstream alone allows.

#include "whale/core/Config.h"

#include <filesystem>
#include <fstream>
#include <functional>
#include <span>
#include <string>

namespace whale::core {

// long-path prefixing,
// ) is opt-in and OFF by default. With the switch off every writer keeps the historical
// `extended_path` behaviour byte-for-byte; only a host that deliberately opts in gets the rules
// implemented by the `is_filename` overload below.
void set_long_path_prefix_enabled(bool enabled) noexcept;
[[nodiscard]] bool long_path_prefix_enabled() noexcept;

// Historical path resolution, unchanged. Kept visible so the opt-in rules can be compared
// against the original output (and so the disabled path is auditable).
[[nodiscard]] std::filesystem::path extended_path(const std::filesystem::path& path);

// rules: Windows only, identity elsewhere. `is_filename` selects the 260-character
// file threshold versus the 248-character (MAX_PATH - 12) directory threshold. This helper does
// not consult the opt-in switch; the atomic writers dispatch on the switch before calling it.
[[nodiscard]] std::filesystem::path extended_path(const std::filesystem::path& path,
                                                  bool is_filename);

// `durable` (the default) flushes the temporary to storage and publishes with
// write-through semantics, so a crash loses neither the new content nor the
// new name. `durable = false` skips the durability flush: the publish is still
// a replace-in-place, so concurrent readers never see a partial file, but a
// power loss may leave the old content instead of the new one. Regenerable
// caches (thumbnails) use this so bulk generation is not I/O-bound.
[[nodiscard]] bool replace_file_atomic(const std::filesystem::path& temporary,
                                       const std::filesystem::path& destination,
                                       std::string* error, bool durable = true);

// Creates the parent directory, writes `bytes` to a sibling temporary and atomically replaces
// `path`. On failure the destination (if it existed) is left untouched and the temporary is
// removed.
[[nodiscard]] bool write_file_atomic(const std::filesystem::path& path,
                                     std::span<const u8> bytes, std::string* error,
                                     bool durable = true);

// A host-unique sibling path for callers that stream their own bytes (for example a large file
// copy). The name contains a per-process random token, so two processes on one share cannot
// collide. The caller owns the file: publish it with replace_file_atomic or remove it.
// Streaming variant for payloads that should not be materialised in one extra
// buffer (for example an image whose pixels already live in memory). `write`
// receives an open binary ofstream; returning false aborts and removes the
// temporary. The directory/temp/durability contract matches the span version.
[[nodiscard]] bool write_file_atomic(const std::filesystem::path& path,
                                     const std::function<bool(std::ofstream&)>& write,
                                     std::string* error, bool durable = true);

[[nodiscard]] std::filesystem::path unique_sibling_path(const std::filesystem::path& destination);

// True for a name produced by unique_sibling_path and for legacy `.tmp` siblings. Directory
// scanners (asset database, content browser, pak builders) use it so an interrupted write is
// never indexed or packed as content.
[[nodiscard]] bool is_atomic_temp(const std::filesystem::path& path);

} // namespace whale::core
