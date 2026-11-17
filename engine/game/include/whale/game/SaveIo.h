#pragma once

#include "whale/core/Config.h"

#include <filesystem>
#include <string>
#include <string_view>

namespace whale::game::save_io {

// Sidecar names used by slot files:
//   slot0.json.tmp     - in-flight write, never treated as a save
//   slot0.json.bak     - previous known-good document
//   slot0.json.corrupt - quarantined document that failed to parse
[[nodiscard]] std::filesystem::path temporary_path(const std::filesystem::path& path);
[[nodiscard]] std::filesystem::path backup_path(const std::filesystem::path& path);
[[nodiscard]] std::filesystem::path corrupt_path(const std::filesystem::path& path);

// On-disk text encoding, decided by the FINAL destination (never by the .tmp
// file). UTF-8 with a BOM is normalized to Utf8NoBom: new writes never keep a
// BOM, but an existing UTF-16 slot keeps its byte order.
enum class TextEncoding {
    Utf8NoBom,
    Utf16LE,
    Utf16BE,
};

// Sniffs the first bytes of `path`. A missing destination gets a fresh UTF-8
// no-BOM file; a destination that exists but whose header cannot be read fails
// safe to UTF-16 LE, so an unreadable file is never silently re-encoded.
[[nodiscard]] TextEncoding encoding_for_destination(const std::filesystem::path& path);

// Reads the file as text, decoding a UTF-16 BOM (both byte orders and surrogate
// pairs) to UTF-8 bytes and stripping a UTF-8 BOM. Files without a BOM - replay
// tapes included - come back verbatim. Decode errors set `error` and clear `out`.
[[nodiscard]] bool read_text(const std::filesystem::path& path, std::string& out,
                             std::string* error = nullptr);

// Writes `text` to `path` through a sibling temporary file, then publishes the
// temporary over the destination with ONE replacing rename. The primary is
// never vacated, so a crash or a held-open target cannot leave the slot absent.
// With `keep_backup` the old primary bytes are snapshotted before publishing and
// committed to `.bak` only after the publish succeeds; with `keep_backup=false`
// no `.bak` is created or touched. The parent directory is created on demand.
// The encoding is sniffed from the destination
// before the temporary is written; no-BOM destinations are byte-identical to
// the original writer. A Windows target that is open or locked is reported with
// a `target_in_use` error and no sidecar or temporary is disturbed.
[[nodiscard]] bool write_atomic(const std::filesystem::path& path, std::string_view text,
                                std::string* error = nullptr, bool keep_backup = true);

// Same atomic/backup contract with an explicit destination encoding. `text` is
// UTF-8 (a leading UTF-8 BOM is ignored). Kept public so callers that already
// know the on-disk encoding do not have to depend on a file being present.
[[nodiscard]] bool write_atomic(const std::filesystem::path& path, std::string_view text,
                                TextEncoding encoding, std::string* error = nullptr,
                                bool keep_backup = true);

// Diagnostic seams for the publish choke point. Both default to null, which is
// exactly the production path; neither changes the on-disk format. The replace
// hook stands in for `whale::core::replace_file_atomic()` on the PRIMARY publish
// only, so a test can observe the instant the slot changes or inject a failure.
using ReplaceFunction = bool (*)(const std::filesystem::path& temporary,
                                 const std::filesystem::path& destination, std::string* error);
using SidecarObserver = void (*)(const std::filesystem::path& sidecar);

void set_replace_function(ReplaceFunction function) noexcept;
void set_sidecar_observer(SidecarObserver observer) noexcept;

struct AtomicReplaceStats {
    u64 publish_attempts = 0;
    u64 publish_failures = 0;
    u64 sidecar_writes = 0;
    u64 target_in_use = 0;
};

[[nodiscard]] AtomicReplaceStats atomic_replace_stats() noexcept;
void reset_atomic_replace_stats() noexcept;

} // namespace whale::game::save_io
