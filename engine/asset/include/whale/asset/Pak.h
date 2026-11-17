#pragma once

#include "whale/asset/AssetId.h"
#include "whale/core/FormatMagic.h"

#include <array>
#include "whale/asset/CookedFormat.h"
#include "whale/asset/Hash.h"

#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace whale::asset {

// WHLPAK container.
//
// v1.0 is the original WHLPAK archive. v1.1 adds delta products (codec 2) so a
// patch layer can store an updated product as a zstd frame prefixed by the
// previous product bytes instead of a complete copy. Readers accept both
// minors; writers emit the current minor.
//
// The container is a flat, little-endian archive. Data blobs are followed by a
// UTF-8 path string table and then the fixed-size entry index. Offsets are
// absolute file offsets. The index is sorted by (AssetId, kind, sub); the path
// table is in the same order. Two independent 128-bit hashes cover the index
// and string table, and every entry stores the hash of its uncompressed bytes.
//
// Codec 0 is an uncompressed blob. Codec 1 is a single zstd frame. Codec 2 is
// an WHALED delta product whose base is resolved from a lower layer. Compression
// is per entry so random access never needs to walk the archive.

inline constexpr std::array<u8, 8> kPakMagic = format::magic_bytes<8>(format::kPak);
inline constexpr u16 kPakMajor = 1;
inline constexpr u16 kPakMinor = 1;
inline constexpr u16 kPakMinorDelta = 1;
inline constexpr u32 kPakHeaderSize = 112;
inline constexpr u32 kPakEntrySize = 96;
inline constexpr u32 kPakDefaultAlignment = 16;
inline constexpr u32 kPakMaxAlignment = 4096;
// Keep the reader's admission limits aligned with the Rust asset auditor.
inline constexpr u64 kPakMaxFileSize = 8ULL * 1024 * 1024 * 1024;
inline constexpr u32 kPakMaxEntryCount = 1u << 22;
inline constexpr u64 kPakMaxRawSize = 1ULL << 31; // 2 GiB per entry
// Opt-in strict string-table validation: one path may not exceed 4096 bytes.
// Real cooked paths are far shorter; the cap exists so a hostile name_size can
// never drive a large allocation before the table is proven consistent. This is
// the Whale analogue of NAME_SIZE (see).
inline constexpr u32 kPakMaxNameSize = 4096;

enum class PakCodec : u8 {
    None = 0,
    Zstd = 1,
    ZstdDelta = 2,
};

struct PakEntry {
    AssetId id;
    ProductKind kind = ProductKind::Mesh;
    u32 sub = 0;
    u64 offset = 0;
    u64 stored_size = 0;
    u64 raw_size = 0;
    u32 align = kPakDefaultAlignment;
    PakCodec codec = PakCodec::None;
    Hash128 hash;      // hash of the uncompressed bytes
    Hash128 path_hash; // hash of the normalized path
    std::string path;  // normalized, forward slashes, relative
};

struct PakBuildEntry {
    std::string path;
    AssetId id; // zero derives make_asset_id(path)
    ProductKind kind = ProductKind::Mesh;
    u32 sub = 0;
    u32 align = 0; // 0 = PakBuildOptions::alignment
    bool compress = false;
    std::vector<u8> bytes;
    // When non-empty, build_pak() tries an WHALED delta against these previous
    // bytes (codec 2). It falls back to a complete blob when the delta is not
    // smaller, so a requested delta never makes the archive larger.
    std::vector<u8> delta_base;
};

struct PakBuildOptions {
    u32 alignment = kPakDefaultAlignment;
    i32 zstd_level = 3;
};

struct PakBuildResult {
    std::vector<u8> bytes;
    u64 build_id = 0;
    Hash128 digest; // hash of the complete pak image
};

// Converts backslashes to forward slashes and strips "./" prefixes. Rejects
// absolute paths, empty components, "." / "..", drive letters and alternate
// data streams (`:`), wildcard/control characters, NUL, trailing dots/spaces
// and Windows reserved device names (`CON`, `NUL`, `COM1`, ...). The result is
// a portable archive key: it is safe to join under an extraction root on every
// supported host filesystem. Packed and extracted paths always use the result
// of this function.
[[nodiscard]] std::string normalize_pak_path(std::string_view path);

// Builds a deterministic pak image. Entries are sorted by (id, kind, sub, path)
// before data is written; padding is zero; no timestamps or host paths are
// stored. Requesting compression stores the zstd frame only when it is smaller
// than the raw blob, so the result is still deterministic.
[[nodiscard]] PakBuildResult build_pak(std::span<const PakBuildEntry> entries,
                                       const PakBuildOptions& options = {}, std::string* error = nullptr);

// Writes build_pak() output atomically (temporary file then rename).
[[nodiscard]] bool write_pak(const std::filesystem::path& path, std::span<const PakBuildEntry> entries,
                             const PakBuildOptions& options = {}, std::string* error = nullptr);

// Options for the file-path overload of PakReader::open(). The defaults keep
// the v1 behaviour: the complete image is read into memory. The metadata-only


struct PakOpenOptions {
    // When true and the archive was opened from a file path, only the header
    // and the path/index tables are read into memory. The data section stays on
    // disk and is fetched lazily, per entry, by read()/read_path()/read_id().
    // Ignored by the in-memory span overload, which always behaves as v1.
    bool leave_payload_on_disk = false;

    // Opt-in CPU-only validation of the path table,
    // ). When true,
    // every per-name length must fit kPakMaxNameSize, the 64-bit summed table
    // budget must fit both INT32_MAX and the resident image, and the per-name
    // sizes must sum exactly to the declared strings blob size. Default false
    // so every existing caller, writer and test keeps byte-identical behavior.
    bool strict_string_table = false;
};

// CPU-side, graphics-independent reader. The whole image is kept in memory for
// v1 so range checks and lookups have one authoritative buffer. With the
// metadata-only open option the resident buffer instead holds just the header,
// path table and entry index; payload bytes are fetched from the source file on
// demand while every entry is still validated against the full declared file.
class PakReader {
public:
    [[nodiscard]] bool open(const std::filesystem::path& path, std::string* error = nullptr);
    [[nodiscard]] bool open(const std::filesystem::path& path, const PakOpenOptions& options,
                            std::string* error = nullptr);
    [[nodiscard]] bool open(std::span<const u8> bytes, std::string* error = nullptr);
    [[nodiscard]] bool open(std::span<const u8> bytes, const PakOpenOptions& options,
                            std::string* error = nullptr);

    [[nodiscard]] const PakEntry* find(std::string_view path) const;
    [[nodiscard]] const PakEntry* find(const AssetId& id, ProductKind kind = ProductKind::Mesh,
                                       u32 sub = 0) const;

    [[nodiscard]] bool read(const PakEntry& entry, std::vector<u8>& bytes,
                            std::string* error = nullptr) const;
    // Resolves a codec-2 delta entry against the exact base bytes. Complete
    // entries are read normally.
    [[nodiscard]] bool read_with_base(const PakEntry& entry, std::span<const u8> base,
                                      std::vector<u8>& bytes, std::string* error = nullptr) const;
    [[nodiscard]] bool read_path(std::string_view path, std::vector<u8>& bytes,
                                 std::string* error = nullptr) const;
    [[nodiscard]] bool read_id(const AssetId& id, ProductKind kind, u32 sub, std::vector<u8>& bytes,
                               std::string* error = nullptr) const;

    // Reads every entry and verifies its uncompressed hash. Fails for archives
    // that contain delta entries because a single archive has no base layer.
    [[nodiscard]] bool verify(std::string* error = nullptr) const;
    [[nodiscard]] bool has_delta_entries() const;

    [[nodiscard]] const std::vector<PakEntry>& entries() const { return entries_; }
    [[nodiscard]] usize size() const { return entries_.size(); }
    [[nodiscard]] u16 major() const { return major_; }
    [[nodiscard]] u16 minor() const { return minor_; }
    [[nodiscard]] u64 build_id() const { return build_id_; }
    [[nodiscard]] Hash128 index_hash() const { return index_hash_; }
    [[nodiscard]] Hash128 strings_hash() const { return strings_hash_; }
    [[nodiscard]] u64 file_size() const { return bytes_.size(); }

    // File offset of the payload (data) section when it is left on disk. Zero
    // for in-memory opens, the default full-read path and zero-payload archives.
    [[nodiscard]] u64 payload_file_offset() const { return payload_file_offset_; }
    // Bytes actually held in memory: the whole image in v1 mode, or just the
    // header + path table + entry index in metadata-only mode.
    [[nodiscard]] usize resident_bytes() const { return bytes_.size(); }

private:
    using SortKey = std::tuple<u64, u64, u32, u32>;

    // Resident view handed to open_impl. In v1 mode `bytes` is the full image
    // and declared_file_size == bytes.size(). In metadata-only mode `bytes` is
    // a compact [header][path table][entry index] buffer and declared_file_size
    // is the real file size, used for all entry bounds checks.
    struct OpenSpec {
        std::span<const u8> bytes;
        u64 declared_file_size = 0;
        bool metadata_only = false;
        bool strict_string_table = false;
        u64 payload_file_offset = 0;
        std::filesystem::path source_path;
    };

    [[nodiscard]] bool open_impl(const OpenSpec& spec, std::string* error);

    std::vector<u8> bytes_;
    std::vector<PakEntry> entries_;
    std::map<std::string, usize> by_path_;
    std::map<SortKey, usize> by_id_;
    u16 major_ = kPakMajor;
    u16 minor_ = kPakMinor;
    u64 build_id_ = 0;
    Hash128 index_hash_;
    Hash128 strings_hash_;
    std::filesystem::path source_path_;
    u64 declared_file_size_ = 0;
    u64 payload_file_offset_ = 0;
    bool metadata_only_ = false;
};

// Options for extract_pak(). An empty `path` extracts every entry.
struct PakExtractOptions {
    std::string path;
    // Existing regular files are replaced atomically. A destination that is a
    // symlink, a directory or a multi-link file is always rejected.
    bool overwrite = true;
};

struct PakExtractResult {
    usize entries = 0;
    u64 bytes = 0;
};

// Extracts archive entries under `root`. Entry components are re-validated
// with normalize_pak_path(), parent directories are created one component at a
// time (symlinked directories are rejected), and every file is written to a
// temporary sibling before being renamed into place. Extraction never writes
// outside `root` and fails closed on a case-insensitive or 8.3 short-name
// collision with an entry already present in a destination directory.
[[nodiscard]] bool extract_pak(const PakReader& reader, const std::filesystem::path& root,
                               PakExtractResult& result, const PakExtractOptions& options = {},
                               std::string* error = nullptr);

} // namespace whale::asset
