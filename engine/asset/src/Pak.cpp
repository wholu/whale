#include "whale/asset/Pak.h"

#include "whale/core/AtomicFile.h"
#include "whale/asset/Delta.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <fstream>
#include <limits>
#include <new>
#include <set>
#include <system_error>
#include <tuple>
#include <zstd.h>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace whale::asset {
namespace {
namespace fs = std::filesystem;

struct PakHeaderRecord {
    u8 magic[8];
    u16 major;
    u16 minor;
    u32 flags;
    u32 entry_count;
    u32 reserved0;
    u64 index_offset;
    u64 index_size;
    u64 strings_offset;
    u64 strings_size;
    u64 data_offset;
    u64 build_id;
    u8 digest[32];
    u64 reserved1;
};

static_assert(sizeof(PakHeaderRecord) == kPakHeaderSize, "PakHeaderRecord must match the 112-byte header");
static_assert(offsetof(PakHeaderRecord, digest) == 72);
static_assert(offsetof(PakHeaderRecord, reserved1) == 104);

struct PakEntryRecord {
    u64 id_hi;
    u64 id_lo;
    u32 kind;
    u32 sub;
    u64 offset;
    u64 stored_size;
    u64 raw_size;
    u8 hash[16];
    u8 path_hash[16];
    u32 name_offset;
    u32 name_size;
    u32 align;
    u8 codec;
    u8 flags;
    u8 reserved[2];
};

static_assert(sizeof(PakEntryRecord) == kPakEntrySize, "PakEntryRecord must match the 96-byte entry");
static_assert(offsetof(PakEntryRecord, path_hash) == 64);
static_assert(offsetof(PakEntryRecord, codec) == 92);

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] u64 align_up(u64 value, u64 alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

[[nodiscard]] bool valid_alignment(u32 alignment) {
    return alignment != 0 && (alignment & (alignment - 1)) == 0 && alignment <= kPakMaxAlignment;
}

[[nodiscard]] bool valid_kind(u32 kind) {
    return product_kind_is_valid(kind);
}



// anything is allocated: a hostile (entry_count, strings_size) pair must fail
// even when the resident buffer is only a header's worth of bytes. INT32_MAX is
// the codec's addressing budget for a batch of name headers; a larger table is
// refused under strict validation regardless of the host's address space.
[[nodiscard]] bool validate_string_table_budget(u64 entry_count, u64 strings_size,
                                                u64 available_bytes, std::string* error) {
    const u64 index_bytes = static_cast<u64>(sizeof(PakEntryRecord)) * entry_count;
    if (strings_size > std::numeric_limits<u64>::max() - index_bytes) {
        set_error(error, "pak strict string table: metadata byte count overflows");
        return false;
    }
    const u64 total = index_bytes + strings_size;
    if (total > static_cast<u64>(std::numeric_limits<i32>::max())) {
        set_error(error, "pak strict string table: metadata byte count exceeds the codec budget");
        return false;
    }
    if (total > available_bytes) {
        set_error(error, "pak strict string table: metadata byte count exceeds the available image");
        return false;
    }
    return true;
}


// One bulk pass over every name header: each name is independently
// length-capped and range-checked, offsets must be contiguous, and the
// accumulated sizes must equal the declared blob exactly. This runs before any
// per-entry view is carved, so a bad header can never reach entry.path.assign().
// The pass is sized by the already-validated index span rather than by the
// header's declared count alone.
[[nodiscard]] bool validate_name_headers(std::span<const u8> index, std::span<const u8> strings,
                                         u64 entry_count, std::string* error) {
    bool headers_ok = true;
    u64 cumulative = 0;
    for (u64 index_index = 0; index_index < entry_count; ++index_index) {
        const usize record_offset = static_cast<usize>(index_index) * kPakEntrySize;
        if (record_offset > index.size() || kPakEntrySize > index.size() - record_offset) {
            set_error(error, "pak strict string table: index is truncated");
            headers_ok = false;
            break;
        }
        PakEntryRecord record{};
        std::memcpy(&record, index.data() + record_offset, sizeof(record));
        if (record.name_size > kPakMaxNameSize) {
            set_error(error, "pak strict string table: name length exceeds the per-name limit");
            headers_ok = false;
            break;
        }
        if (static_cast<u64>(record.name_offset) > strings.size() ||
            static_cast<u64>(record.name_size) > static_cast<u64>(strings.size()) - record.name_offset) {
            set_error(error, "pak strict string table: name is outside the strings blob");
            headers_ok = false;
            break;
        }
        // build_pak() writes paths back-to-back in index order. Requiring each
        // offset to equal the running sum rejects overlaps and interior gaps
        // even when the total happens to match the declared blob size.
        if (static_cast<u64>(record.name_offset) != cumulative) {
            set_error(error, "pak strict string table: name offsets are not contiguous");
            headers_ok = false;
            break;
        }
        cumulative += record.name_size;
    }
    // Re-check the bulk pass before any entry is parsed: the validation result
    // is authoritative only after every header has been visited.
    if (!headers_ok) {
        return false;
    }
    if (cumulative != strings.size()) {
        set_error(error, "pak strict string table: name sizes do not sum to the strings blob size");
        return false;
    }
    return true;
}

[[nodiscard]] char ascii_lower(char value) {
    return value >= 'A' && value <= 'Z' ? static_cast<char>(value - 'A' + 'a') : value;
}

// Case folding is ASCII-only on purpose: archive keys are restricted to ASCII
// punctuation and UTF-8 payload bytes, and Unicode case folding is locale
// dependent. Windows alias checks therefore cover the same alphabet as the
// writer-side check.
[[nodiscard]] std::string fold_ascii(std::string_view text) {
    std::string folded;
    folded.reserve(text.size());
    for (const char character : text) {
        folded.push_back(ascii_lower(character));
    }
    return folded;
}

[[nodiscard]] bool equals_ascii_ci(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) {
        return false;
    }
    for (usize index = 0; index < left.size(); ++index) {
        if (ascii_lower(left[index]) != ascii_lower(right[index])) {
            return false;
        }
    }
    return true;
}

// Device names are reserved on Windows even with an extension ("CON.txt") and
// in any case. A component that matches one is never a portable archive key.
[[nodiscard]] bool reserved_windows_component(std::string_view component) {
    const usize dot = component.find('.');
    const std::string_view base = dot == std::string_view::npos ? component : component.substr(0, dot);
    if (equals_ascii_ci(base, "con") || equals_ascii_ci(base, "prn") || equals_ascii_ci(base, "aux") ||
        equals_ascii_ci(base, "nul") || equals_ascii_ci(base, "conin$") ||
        equals_ascii_ci(base, "conout$") || equals_ascii_ci(base, "clock$")) {
        return true;
    }
    if (base.size() == 4) {
        const std::string_view prefix = base.substr(0, 3);
        const char digit = base[3];
        if (digit >= '1' && digit <= '9' &&
            (equals_ascii_ci(prefix, "com") || equals_ascii_ci(prefix, "lpt"))) {
            return true;
        }
    }
    return false;
}

void write_hash(u8* destination, const Hash128& hash) {
    for (u32 index = 0; index < 8; ++index) {
        destination[index] = static_cast<u8>(hash.hi >> (index * 8));
        destination[index + 8] = static_cast<u8>(hash.lo >> (index * 8));
    }
}

[[nodiscard]] Hash128 read_hash(const u8* source) {
    Hash128 hash;
    for (u32 index = 0; index < 8; ++index) {
        hash.hi |= static_cast<u64>(source[index]) << (index * 8);
        hash.lo |= static_cast<u64>(source[index + 8]) << (index * 8);
    }
    return hash;
}

[[nodiscard]] bool read_file(const std::filesystem::path& path, std::vector<u8>& bytes, std::string* error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        set_error(error, "failed to open " + path.string());
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        set_error(error, "failed to size " + path.string());
        return false;
    }
    const u64 file_size = static_cast<u64>(size);
    if (file_size > kPakMaxFileSize || file_size > std::numeric_limits<usize>::max()) {
        set_error(error, "pak exceeds the maximum supported file size");
        return false;
    }
    const usize allocation_size = static_cast<usize>(size);
    if (allocation_size > bytes.max_size()) {
        set_error(error, "pak exceeds the maximum supported file size");
        return false;
    }
    file.seekg(0, std::ios::beg);
    try {
        bytes.resize(allocation_size);
    } catch (const std::bad_alloc&) {
        set_error(error, "failed to allocate memory for pak file");
        return false;
    }
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), size);
        if (!file) {
            set_error(error, "failed to read " + path.string());
            return false;
        }
    }
    return true;
}


// read a bounded range from a pak file without keeping a handle open across
// calls. A failed read always clears `out` so a stale payload can never be
// mistaken for the requested one.
[[nodiscard]] bool read_file_range(const fs::path& path, u64 offset, u64 size, std::vector<u8>& out,
                                   std::string* error) {
    out.clear();
    if (size == 0) {
        return true;
    }
    if (size > static_cast<u64>(std::numeric_limits<usize>::max()) || size > out.max_size()) {
        set_error(error, "pak range exceeds the maximum supported size");
        return false;
    }
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        set_error(error, "failed to open " + path.string());
        return false;
    }
    file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!file) {
        set_error(error, "failed to seek " + path.string());
        return false;
    }
    try {
        out.resize(static_cast<usize>(size));
    } catch (const std::bad_alloc&) {
        set_error(error, "failed to allocate " + std::to_string(size) + " bytes for " + path.string());
        return false;
    }
    file.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size));
    if (!file) {
        out.clear();
        set_error(error, "failed to read " + path.string());
        return false;
    }
    return true;
}

// Validates a delta entry's fixed header without reading its (lazy) payload.
// parse_delta_header() ties payload_size to the span length, so the header is
// validated on a copy whose payload_size bytes are zeroed and the real value is
// checked against the entry's declared stored size separately. This preserves
// v1's validation rules and error text while touching only 64 bytes on disk.
[[nodiscard]] bool validate_delta_header_at(const fs::path& path, u64 offset, u64 stored_size,
                                            DeltaInfo& info, std::string* error) {
    std::vector<u8> header;
    if (!read_file_range(path, offset, kDeltaHeaderSize, header, error)) {
        return false;
    }
    u64 real_payload_size = 0;
    for (u32 index = 0; index < 8; ++index) {
        real_payload_size |= static_cast<u64>(header[40 + index]) << (index * 8);
    }
    std::vector<u8> probe = header;
    for (u32 index = 40; index < 48; ++index) {
        probe[static_cast<usize>(index)] = 0;
    }
    if (!parse_delta_header(probe, info, error)) {
        return false;
    }
    if (real_payload_size != stored_size - kDeltaHeaderSize) {
        set_error(error, "delta payload size does not match the file");
        return false;
    }
    return true;
}

[[nodiscard]] bool compress_zstd(std::span<const u8> source, i32 level, std::vector<u8>& output) {
    output.resize(ZSTD_compressBound(source.size()));
    const size_t written = ZSTD_compress(output.data(), output.size(), source.data(), source.size(), level);
    if (ZSTD_isError(written) != 0) {
        output.clear();
        return false;
    }
    output.resize(written);
    return true;
}

struct PreparedEntry {
    PakEntry entry;
    std::vector<u8> payload;
};

[[nodiscard]] bool sort_less(const PreparedEntry& a, const PreparedEntry& b) {
    return std::tie(a.entry.id.hi, a.entry.id.lo, a.entry.kind, a.entry.sub, a.entry.path) <
           std::tie(b.entry.id.hi, b.entry.id.lo, b.entry.kind, b.entry.sub, b.entry.path);
}

// Canonical candidate must stay lexically inside the canonical root. Both
// arguments are already resolved; symlink components are rejected before this
// check runs.
[[nodiscard]] bool path_is_within(const fs::path& root, const fs::path& candidate) {
    const fs::path relative = candidate.lexically_relative(root);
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

// Returns the 8.3 short name Windows reports for an existing path, or an empty
// string when the volume has short names disabled. The alias is only used for
// collision detection, never as an extraction destination.
#if defined(_WIN32)
[[nodiscard]] std::string short_alias_name(const fs::path& path) {
    const DWORD needed = GetShortPathNameW(path.c_str(), nullptr, 0);
    if (needed == 0) {
        return {};
    }
    std::wstring buffer(needed, L'\0');
    const DWORD written = GetShortPathNameW(path.c_str(), buffer.data(), needed);
    if (written == 0 || written >= needed) {
        return {};
    }
    buffer.resize(written);
    return fs::path(buffer).filename().generic_string();
}
#else
[[nodiscard]] std::string short_alias_name(const fs::path&) {
    return {};
}
#endif

[[nodiscard]] std::string claim_key(std::string_view parent, std::string_view name) {
    std::string key(parent);
    if (!key.empty()) {
        key.push_back('/');
    }
    key.append(name);
    return fold_ascii(key);
}

// symlink_status() covers symbolic links; Windows directory junctions and
// volume mount points are reparse points that some runtimes report as plain
// directories, so the attribute is checked directly as well. Extraction never
// follows either kind of link.
[[nodiscard]] bool is_link_like(const fs::path& path) {
    std::error_code code;
    const fs::file_status status = fs::symlink_status(path, code);
    if (!code && fs::is_symlink(status)) {
        return true;
    }
#if defined(_WIN32)
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return true;
    }
#endif
    return false;
}

// Existing files keep their short names for as long as they exist, so the
// directory is scanned once per parent before the first entry is written. A
// short name that is identical to the long name is not registered: it is the
// file's own 8.3 name and could never alias a different archive entry.
[[nodiscard]] bool register_directory_aliases(const fs::path& directory, std::string_view relative_parent,
                                              std::set<std::string>& claims, std::string* error) {
    std::error_code code;
    fs::directory_iterator iterator(directory, fs::directory_options::skip_permission_denied, code);
    if (code) {
        set_error(error, "failed to scan extraction directory " + directory.string() + ": " +
                             code.message());
        return false;
    }
    const fs::directory_iterator end;
    while (iterator != end) {
        const std::string alias = short_alias_name(iterator->path());
        if (!alias.empty() && !equals_ascii_ci(alias, iterator->path().filename().generic_string())) {
            claims.insert(claim_key(relative_parent, alias));
        }
        iterator.increment(code);
        if (code) {
            set_error(error, "failed to scan extraction directory " + directory.string() + ": " +
                                 code.message());
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool write_extracted_file(const fs::path& destination, std::span<const u8> bytes,
                                        std::string* error) {
    return whale::core::write_file_atomic(destination, bytes, error);
}

} // namespace

std::string normalize_pak_path(std::string_view path) {
    std::string normalized;
    normalized.reserve(path.size());

    std::string_view remaining = path;
    while (!remaining.empty()) {
        const usize separator = remaining.find_first_of("/\\");
        const std::string_view component =
            separator == std::string_view::npos ? remaining : remaining.substr(0, separator);
        if (component.empty() || component == "." || component == "..") {
            return {};
        }
        for (const char character : component) {
            const unsigned char value = static_cast<unsigned char>(character);
            if (value == 0 || value < 0x20 || character == ':' || character == '*' || character == '?' ||
                character == '"' || character == '<' || character == '>' || character == '|') {
                return {};
            }
        }
        // Windows strips trailing dots and spaces from a component, which turns
        // "foo." / "foo " into "foo" and can alias an unrelated entry.
        if (component.back() == '.' || component.back() == ' ') {
            return {};
        }
        // Device names resolve to character devices even with an extension, so
        // "CON", "nul.log" and "COM1" are not usable archive keys.
        if (reserved_windows_component(component)) {
            return {};
        }
        if (!normalized.empty()) {
            normalized.push_back('/');
        }
        normalized.append(component);
        if (separator == std::string_view::npos) {
            break;
        }
        remaining = remaining.substr(separator + 1);
        if (remaining.empty()) {
            return {};
        }
    }
    return normalized;
}

PakBuildResult build_pak(std::span<const PakBuildEntry> entries, const PakBuildOptions& options,
                         std::string* error) {
    PakBuildResult result;
    if (!valid_alignment(options.alignment)) {
        set_error(error, "invalid pak alignment " + std::to_string(options.alignment));
        return result;
    }
    if (options.zstd_level < 1 || options.zstd_level > 19) {
        set_error(error, "zstd level must be in [1, 19]");
        return result;
    }

    std::vector<PreparedEntry> prepared;
    prepared.reserve(entries.size());
    // Paths are unique across the whole archive, not just between sort-adjacent
    // entries: the index is ordered by identity, so two entries with the same
    // path but different IDs are not neighbours and would otherwise produce an
    // image that the reader rejects as a duplicate path.
    std::set<std::string> seen_paths;
    std::set<std::string> seen_folded_paths;
    const auto path_is_free = [&](const std::string& path, std::string* reason) -> bool {
        if (seen_paths.count(path) != 0) {
            *reason = "duplicate pak path \"" + path + "\"";
            return false;
        }
        if (seen_folded_paths.count(fold_ascii(path)) != 0) {
            *reason = "pak path \"" + path + "\" case-aliases another entry";
            return false;
        }
        // A path cannot be both a file and a directory: extracting "data/x"
        // and "data/x/y" would require "data/x" to be a file and a directory.
        const std::string prefix = path + "/";
        for (usize separator = path.find('/'); separator != std::string::npos;
             separator = path.find('/', separator + 1)) {
            if (seen_paths.count(path.substr(0, separator)) != 0) {
                *reason = "pak path \"" + path + "\" is nested under another entry";
                return false;
            }
        }
        const auto nested = seen_paths.lower_bound(prefix);
        if (nested != seen_paths.end() && nested->compare(0, prefix.size(), prefix) == 0) {
            *reason = "pak path \"" + path + "\" is a directory of another entry";
            return false;
        }
        return true;
    };
    for (const PakBuildEntry& source : entries) {
        PreparedEntry entry;
        entry.entry.path = normalize_pak_path(source.path);
        if (entry.entry.path.empty()) {
            set_error(error, "invalid pak path \"" + source.path + "\"");
            return result;
        }
        std::string reason;
        if (!path_is_free(entry.entry.path, &reason)) {
            set_error(error, reason);
            return result;
        }
        seen_paths.insert(entry.entry.path);
        seen_folded_paths.insert(fold_ascii(entry.entry.path));

        entry.entry.id = source.id.valid() ? source.id : make_asset_id(entry.entry.path);
        entry.entry.kind = source.kind;
        entry.entry.sub = source.sub;
        entry.entry.align = source.align == 0 ? options.alignment : source.align;
        if (!valid_kind(static_cast<u32>(source.kind))) {
            set_error(error, "invalid product kind for \"" + entry.entry.path + "\"");
            return result;
        }
        if (!valid_alignment(entry.entry.align)) {
            set_error(error, "invalid entry alignment for \"" + entry.entry.path + "\"");
            return result;
        }

        entry.entry.raw_size = source.bytes.size();
        if (entry.entry.raw_size > kPakMaxRawSize) {
            set_error(error, "entry \"" + entry.entry.path + "\" exceeds the pak entry size limit");
            return result;
        }
        entry.entry.hash = hash128(source.bytes);
        entry.entry.path_hash = hash128(entry.entry.path);

        if (source.compress && !source.bytes.empty()) {
            std::vector<u8> compressed;
            if (!compress_zstd(source.bytes, options.zstd_level, compressed)) {
                set_error(error, "zstd compression failed for \"" + entry.entry.path + "\"");
                return result;
            }
            if (compressed.size() < source.bytes.size()) {
                entry.entry.codec = PakCodec::Zstd;
                entry.payload = std::move(compressed);
            } else {
                entry.entry.codec = PakCodec::None;
                entry.payload = source.bytes;
            }
        } else {
            entry.entry.codec = PakCodec::None;
            entry.payload = source.bytes;
        }
        if (!source.delta_base.empty()) {
            std::vector<u8> delta;
            if (make_delta(source.delta_base, source.bytes, options.zstd_level, delta) &&
                delta.size() < entry.payload.size()) {
                entry.entry.codec = PakCodec::ZstdDelta;
                entry.payload = std::move(delta);
            }
        }
        entry.entry.stored_size = entry.payload.size();
        prepared.push_back(std::move(entry));
    }

    std::sort(prepared.begin(), prepared.end(), sort_less);
    for (usize index = 0; index < prepared.size(); ++index) {
        if (index != 0) {
            const PakEntry& previous = prepared[index - 1].entry;
            const PakEntry& current = prepared[index].entry;
            if (previous.id == current.id && previous.kind == current.kind && previous.sub == current.sub) {
                set_error(error, "duplicate pak product identity for \"" + current.path + "\"");
                return result;
            }
        }
    }
    if (prepared.size() > 0xFFFFFFFFULL) {
        set_error(error, "pak has too many entries");
        return result;
    }

    u64 offset = kPakHeaderSize;
    for (PreparedEntry& entry : prepared) {
        offset = align_up(offset, entry.entry.align);
        entry.entry.offset = offset;
        offset += entry.entry.stored_size;
    }
    const u64 strings_offset = align_up(offset, kPakDefaultAlignment);

    std::string strings;
    usize strings_size = 0;
    for (const PreparedEntry& entry : prepared) {
        strings_size += entry.entry.path.size();
    }
    if (strings_size > 0xFFFFFFFFULL) {
        set_error(error, "pak path table is too large");
        return result;
    }
    strings.reserve(strings_size);

    std::vector<u8> index(static_cast<usize>(prepared.size() * kPakEntrySize), 0);
    for (usize index_index = 0; index_index < prepared.size(); ++index_index) {
        const PakEntry& entry = prepared[index_index].entry;
        PakEntryRecord record{};
        record.id_hi = entry.id.hi;
        record.id_lo = entry.id.lo;
        record.kind = static_cast<u32>(entry.kind);
        record.sub = entry.sub;
        record.offset = entry.offset;
        record.stored_size = entry.stored_size;
        record.raw_size = entry.raw_size;
        write_hash(record.hash, entry.hash);
        write_hash(record.path_hash, entry.path_hash);
        record.name_offset = static_cast<u32>(strings.size());
        record.name_size = static_cast<u32>(entry.path.size());
        record.align = entry.align;
        record.codec = static_cast<u8>(entry.codec);
        strings.append(entry.path);
        std::memcpy(index.data() + index_index * kPakEntrySize, &record, sizeof(record));
    }

    const u64 index_offset = align_up(strings_offset + strings.size(), kPakDefaultAlignment);
    const u64 index_size = index.size();
    const u64 total_size = index_offset + index_size;

    PakHeaderRecord header{};
    std::memcpy(header.magic, kPakMagic.data(), sizeof(header.magic));
    header.major = kPakMajor;
    header.minor = kPakMinor;
    header.entry_count = static_cast<u32>(prepared.size());
    header.index_offset = index_offset;
    header.index_size = index_size;
    header.strings_offset = strings_offset;
    header.strings_size = strings.size();
    header.data_offset = kPakHeaderSize;
    const Hash128 index_hash = hash128(index);
    const Hash128 strings_hash =
        hash128(std::span<const u8>(reinterpret_cast<const u8*>(strings.data()), strings.size()));
    write_hash(header.digest, index_hash);
    write_hash(header.digest + 16, strings_hash);
    header.build_id = hash_combine(index_hash, strings_hash).hi;
    result.build_id = header.build_id;

    result.bytes.assign(static_cast<usize>(total_size), 0);
    std::memcpy(result.bytes.data(), &header, sizeof(header));
    for (const PreparedEntry& entry : prepared) {
        if (!entry.payload.empty()) {
            std::memcpy(result.bytes.data() + entry.entry.offset, entry.payload.data(), entry.payload.size());
        }
    }
    if (!strings.empty()) {
        std::memcpy(result.bytes.data() + strings_offset, strings.data(), strings.size());
    }
    if (!index.empty()) {
        std::memcpy(result.bytes.data() + index_offset, index.data(), index.size());
    }
    result.digest = hash128(result.bytes);
    return result;
}

bool write_pak(const std::filesystem::path& path, std::span<const PakBuildEntry> entries,
               const PakBuildOptions& options, std::string* error) {
    const PakBuildResult result = build_pak(entries, options, error);
    if (result.bytes.size() < kPakHeaderSize) {
        return false;
    }
    return whale::core::write_file_atomic(path, result.bytes, error);
}

bool PakReader::open(const std::filesystem::path& path, std::string* error) {
    return open(path, PakOpenOptions{}, error);
}

bool PakReader::open(const std::filesystem::path& path, const PakOpenOptions& options, std::string* error) {
    if (!options.leave_payload_on_disk) {
        // v1 path, byte-for-byte unchanged.
        std::vector<u8> bytes;
        if (!read_file(path, bytes, error)) {
            return false;
        }
        return open(std::span<const u8>(bytes), options, error);
    }


    // payload resident. Read the header, then seek past the data section and
    // read only the path table and entry index into a compact view.
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        set_error(error, "failed to open " + path.string());
        return false;
    }
    const std::streamoff declared = file.tellg();
    if (declared < static_cast<std::streamoff>(kPakHeaderSize)) {
        set_error(error, "pak is smaller than its header");
        return false;
    }
    const u64 file_size = static_cast<u64>(declared);
    if (file_size > kPakMaxFileSize || file_size > std::numeric_limits<usize>::max()) {
        set_error(error, "pak exceeds the maximum supported file size");
        return false;
    }

    std::vector<u8> header(static_cast<usize>(kPakHeaderSize));
    file.seekg(0, std::ios::beg);
    file.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
    if (!file) {
        set_error(error, "failed to read " + path.string());
        return false;
    }
    PakHeaderRecord record{};
    std::memcpy(&record, header.data(), sizeof(record));

    // Cheap pre-flight so hostile offsets are never used to seek. The checks
    // mirror v1's order so a rejected header reports the same error in both
    // modes; the full set still runs in open_impl on the assembled view.
    if (std::memcmp(record.magic, kPakMagic.data(), sizeof(record.magic)) != 0) {
        set_error(error, "pak magic mismatch");
        return false;
    }
    if (record.major != kPakMajor) {
        set_error(error, "unsupported pak major version " + std::to_string(record.major));
        return false;
    }
    if (record.minor > kPakMinor) {
        set_error(error, "unsupported pak minor version " + std::to_string(record.minor));
        return false;
    }
    if (record.flags != 0 || record.reserved0 != 0 || record.reserved1 != 0) {
        set_error(error, "pak header flags/reserved fields are invalid");
        return false;
    }
    if (record.entry_count > kPakMaxEntryCount) {
        set_error(error, "pak entry count exceeds the supported limit");
        return false;
    }
    if (record.data_offset != kPakHeaderSize) {
        set_error(error, "pak data offset is invalid");
        return false;
    }
    if (record.index_offset % kPakDefaultAlignment != 0 ||
        record.strings_offset % kPakDefaultAlignment != 0) {
        set_error(error, "pak tables are not aligned");
        return false;
    }
    if (record.strings_offset < record.data_offset || record.index_offset < record.strings_offset) {
        set_error(error, "pak section order is invalid");
        return false;
    }
    if (record.strings_size > record.index_offset - record.strings_offset) {
        set_error(error, "pak string table overlaps the index");
        return false;
    }
    if (record.index_offset > file_size || record.index_size > file_size - record.index_offset) {
        set_error(error, "pak index is truncated");
        return false;
    }
    if (record.index_offset + record.index_size != file_size) {
        set_error(error, "pak has trailing bytes after the index");
        return false;
    }
    const u64 view_size = static_cast<u64>(kPakHeaderSize) + record.strings_size + record.index_size;
    if (view_size > kPakMaxFileSize || view_size > header.max_size()) {
        set_error(error, "pak exceeds the maximum supported file size");
        return false;
    }

    // Compact resident view: [header][path table][entry index]. All offsets in
    // this buffer are relative to the view; entry offsets stay absolute file
    // offsets and are checked against `file_size` by open_impl.
    std::vector<u8> compact;
    try {
        compact.resize(static_cast<usize>(view_size));
    } catch (const std::bad_alloc&) {
        set_error(error, "failed to allocate memory for pak metadata");
        return false;
    }
    std::memcpy(compact.data(), header.data(), header.size());
    if (record.strings_size != 0) {
        file.seekg(static_cast<std::streamoff>(record.strings_offset), std::ios::beg);
        file.read(reinterpret_cast<char*>(compact.data() + kPakHeaderSize),
                  static_cast<std::streamsize>(record.strings_size));
        if (!file) {
            set_error(error, "failed to read " + path.string());
            return false;
        }
    }
    if (record.index_size != 0) {
        file.seekg(static_cast<std::streamoff>(record.index_offset), std::ios::beg);
        file.read(reinterpret_cast<char*>(compact.data() + kPakHeaderSize + record.strings_size),
                  static_cast<std::streamsize>(record.index_size));
        if (!file) {
            set_error(error, "failed to read " + path.string());
            return false;
        }
    }

    OpenSpec spec;
    spec.bytes = std::span<const u8>(compact);
    spec.declared_file_size = file_size;
    spec.metadata_only = true;
    spec.strict_string_table = options.strict_string_table;
    // Zero-payload archives have no lazy data to anchor; record offset 0.
    spec.payload_file_offset = record.strings_offset > record.data_offset ? record.data_offset : 0;
    spec.source_path = path;
    return open_impl(spec, error);
}

bool PakReader::open(std::span<const u8> bytes, std::string* error) {
    return open(bytes, PakOpenOptions{}, error);
}

bool PakReader::open(std::span<const u8> bytes, const PakOpenOptions& options, std::string* error) {
    OpenSpec spec;
    spec.bytes = bytes;
    spec.declared_file_size = bytes.size();
    spec.strict_string_table = options.strict_string_table;
    return open_impl(spec, error);
}

bool PakReader::open_impl(const OpenSpec& spec, std::string* error) try {
    const std::span<const u8> bytes = spec.bytes;
    bytes_.clear();
    entries_.clear();
    by_path_.clear();
    by_id_.clear();
    major_ = kPakMajor;
    minor_ = kPakMinor;
    build_id_ = 0;
    index_hash_ = Hash128{};
    strings_hash_ = Hash128{};
    source_path_ = spec.source_path;
    declared_file_size_ = spec.declared_file_size;
    payload_file_offset_ = 0;
    metadata_only_ = spec.metadata_only;

    if (spec.declared_file_size > kPakMaxFileSize) {
        set_error(error, "pak exceeds the maximum supported file size");
        return false;
    }
    if (bytes.size() > bytes_.max_size()) {
        set_error(error, "pak exceeds the maximum supported file size");
        return false;
    }
    if (bytes.size() < kPakHeaderSize) {
        set_error(error, "pak is smaller than its header");
        return false;
    }
    PakHeaderRecord header{};
    std::memcpy(&header, bytes.data(), sizeof(header));

    if (std::memcmp(header.magic, kPakMagic.data(), sizeof(header.magic)) != 0) {
        set_error(error, "pak magic mismatch");
        return false;
    }
    if (header.major != kPakMajor) {
        set_error(error, "unsupported pak major version " + std::to_string(header.major));
        return false;
    }
    if (header.minor > kPakMinor) {
        set_error(error, "unsupported pak minor version " + std::to_string(header.minor));
        return false;
    }
    if (header.flags != 0 || header.reserved0 != 0 || header.reserved1 != 0) {
        set_error(error, "pak header flags/reserved fields are invalid");
        return false;
    }
    if (header.entry_count > kPakMaxEntryCount) {
        set_error(error, "pak entry count exceeds the supported limit");
        return false;
    }
    if (header.entry_count > entries_.max_size()) {
        set_error(error, "pak entry count exceeds the supported limit");
        return false;
    }
    // Strict-only, fail-before-allocation budget. This precedes the section
    // bounds checks so a header claiming ~4 GiB of strings over a header-sized
    // buffer is rejected by the budget guard, not after the tables are carved.
    if (spec.strict_string_table &&
        !validate_string_table_budget(header.entry_count, header.strings_size,
                                      static_cast<u64>(bytes.size()) - kPakHeaderSize, error)) {
        return false;
    }
    if (header.data_offset != kPakHeaderSize) {
        set_error(error, "pak data offset is invalid");
        return false;
    }
    if (header.index_offset % kPakDefaultAlignment != 0 ||
        header.strings_offset % kPakDefaultAlignment != 0) {
        set_error(error, "pak tables are not aligned");
        return false;
    }
    if (header.strings_offset < header.data_offset || header.index_offset < header.strings_offset) {
        set_error(error, "pak section order is invalid");
        return false;
    }
    if (header.strings_size > header.index_offset - header.strings_offset) {
        set_error(error, "pak string table overlaps the index");
        return false;
    }
    // Bounds are checked against the FULL declared file size, never against the
    // compact metadata view: an entry may point into payload bytes we did not
    // read. In v1 mode declared_file_size == bytes.size(), so this is identical
    // to the original checks.
    if (header.index_offset > spec.declared_file_size ||
        header.index_size > spec.declared_file_size - header.index_offset) {
        set_error(error, "pak index is truncated");
        return false;
    }
    if (header.index_offset + header.index_size != spec.declared_file_size) {
        set_error(error, "pak has trailing bytes after the index");
        return false;
    }
    const u64 expected_index_size = static_cast<u64>(header.entry_count) * kPakEntrySize;
    if (header.index_size != expected_index_size) {
        set_error(error, "pak index size does not match its entry count");
        return false;
    }

    // In metadata-only mode the tables were packed tightly after the header;
    // in v1 mode their offsets are absolute file offsets into the full image.
    const u64 strings_base = spec.metadata_only ? static_cast<u64>(kPakHeaderSize) : header.strings_offset;
    const u64 index_base = spec.metadata_only ? static_cast<u64>(kPakHeaderSize) + header.strings_size
                                              : header.index_offset;
    if (strings_base > bytes.size() || header.strings_size > bytes.size() - strings_base ||
        index_base > bytes.size() || header.index_size > bytes.size() - index_base) {
        set_error(error, "pak metadata view is truncated");
        return false;
    }
    const std::span<const u8> strings =
        bytes.subspan(static_cast<usize>(strings_base), static_cast<usize>(header.strings_size));
    const std::span<const u8> index =
        bytes.subspan(static_cast<usize>(index_base), static_cast<usize>(header.index_size));
    index_hash_ = hash128(index);
    strings_hash_ = hash128(strings);
    {
        u8 expected[16] = {};
        write_hash(expected, index_hash_);
        if (std::memcmp(header.digest, expected, sizeof(expected)) != 0) {
            set_error(error, "pak index digest mismatch");
            return false;
        }
    }
    {
        u8 expected[16] = {};
        write_hash(expected, strings_hash_);
        if (std::memcmp(header.digest + 16, expected, sizeof(expected)) != 0) {
            set_error(error, "pak string table digest mismatch");
            return false;
        }
    }
    if (header.build_id != hash_combine(index_hash_, strings_hash_).hi) {
        set_error(error, "pak build id mismatch");
        return false;
    }

    // Bulk string-table validation, opt-in. The whole table is proven consistent
    // before a single entry record is turned into a path; any failure here
    // returns with entries_ still empty and no allocation for the path table.
    if (spec.strict_string_table &&
        !validate_name_headers(index, strings, header.entry_count, error)) {
        return false;
    }

    bytes_.assign(bytes.begin(), bytes.end());
    entries_.reserve(header.entry_count);
    std::set<std::string> folded_paths;
    u64 previous_end = header.data_offset;
    for (u32 index_index = 0; index_index < header.entry_count; ++index_index) {
        PakEntryRecord record{};
        std::memcpy(&record, index.data() + static_cast<usize>(index_index) * kPakEntrySize, sizeof(record));

        PakEntry entry;
        entry.id = AssetId{record.id_hi, record.id_lo};
        entry.kind = static_cast<ProductKind>(record.kind);
        entry.sub = record.sub;
        entry.offset = record.offset;
        entry.stored_size = record.stored_size;
        entry.raw_size = record.raw_size;
        entry.align = record.align;
        entry.codec = static_cast<PakCodec>(record.codec);
        entry.hash = read_hash(record.hash);
        entry.path_hash = read_hash(record.path_hash);

        if (!entry.id.valid()) {
            set_error(error, "pak entry has an invalid asset id");
            return false;
        }
        if (!valid_kind(record.kind)) {
            set_error(error, "pak entry has an invalid product kind");
            return false;
        }
        if (record.flags != 0 || record.reserved[0] != 0 || record.reserved[1] != 0) {
            set_error(error, "pak entry has invalid flags/reserved fields");
            return false;
        }
        if (!valid_alignment(entry.align) || entry.offset % entry.align != 0) {
            set_error(error, "pak entry has an invalid alignment");
            return false;
        }
        // header.strings_offset is the declared end of the data section from
        // the header, so these bounds hold even though the payload bytes were
        // not read in metadata-only mode.
        if (entry.offset < header.data_offset || entry.offset > header.strings_offset) {
            set_error(error, "pak entry offset is outside the data region");
            return false;
        }
        if (entry.stored_size > header.strings_offset - entry.offset) {
            set_error(error, "pak entry data is truncated");
            return false;
        }
        if (entry.offset < previous_end) {
            set_error(error, "pak entry data ranges overlap or are out of order");
            return false;
        }
        previous_end = entry.offset + entry.stored_size;
        if (entry.raw_size > kPakMaxRawSize) {
            set_error(error, "pak entry exceeds the raw size limit");
            return false;
        }
        if (entry.codec == PakCodec::None) {
            if (entry.stored_size != entry.raw_size) {
                set_error(error, "uncompressed pak entry has mismatched sizes");
                return false;
            }
        } else if (entry.codec == PakCodec::Zstd) {
            if (entry.raw_size == 0 || entry.stored_size == 0) {
                set_error(error, "compressed pak entry is empty");
                return false;
            }
        } else if (entry.codec == PakCodec::ZstdDelta) {
            if (header.minor < kPakMinorDelta) {
                set_error(error, "pak entry uses a delta codec not allowed by its minor version");
                return false;
            }
            if (entry.stored_size < kDeltaHeaderSize) {
                set_error(error, "delta pak entry is too small");
                return false;
            }
            DeltaInfo info;
            if (spec.metadata_only) {
                if (!validate_delta_header_at(spec.source_path, entry.offset, entry.stored_size, info,
                                              error)) {
                    return false;
                }
            } else {
                const std::span<const u8> payload = bytes.subspan(
                    static_cast<usize>(entry.offset), static_cast<usize>(entry.stored_size));
                if (!parse_delta_header(payload, info, error)) {
                    return false;
                }
            }
            if (info.raw_size != entry.raw_size) {
                set_error(error, "delta pak entry size disagrees with its header");
                return false;
            }
            if (info.base_size == 0) {
                set_error(error, "delta pak entry has an empty base");
                return false;
            }
        } else {
            set_error(error, "pak entry uses an unknown codec");
            return false;
        }
        if (record.name_offset > header.strings_size ||
            record.name_size > header.strings_size - record.name_offset) {
            set_error(error, "pak entry path is outside the string table");
            return false;
        }
        if (record.name_size == 0) {
            set_error(error, "pak entry has an empty path");
            return false;
        }
        entry.path.assign(reinterpret_cast<const char*>(strings.data() + record.name_offset),
                          record.name_size);
        if (normalize_pak_path(entry.path) != entry.path) {
            set_error(error, "pak entry path is not normalized");
            return false;
        }
        if (hash128(entry.path) != entry.path_hash) {
            set_error(error, "pak entry path hash mismatch");
            return false;
        }

        if (!entries_.empty()) {
            const PakEntry& previous = entries_.back();
            const auto previous_key = std::tie(previous.id.hi, previous.id.lo, previous.kind, previous.sub);
            const auto current_key = std::tie(entry.id.hi, entry.id.lo, entry.kind, entry.sub);
            if (!(previous_key < current_key)) {
                set_error(error, "pak index is not sorted or contains a duplicate product");
                return false;
            }
        }
        if (!folded_paths.insert(fold_ascii(entry.path)).second) {
            set_error(error, "pak path \"" + entry.path +
                                 "\" aliases another entry on a case-insensitive filesystem");
            return false;
        }
        {
            // A path may not also be a directory prefix of another entry, or
            // extraction would need one name to be both a file and a directory.
            const std::string prefix = entry.path + "/";
            for (usize separator = entry.path.find('/'); separator != std::string::npos;
                 separator = entry.path.find('/', separator + 1)) {
                if (by_path_.count(entry.path.substr(0, separator)) != 0) {
                    set_error(error, "pak entry \"" + entry.path + "\" is nested under another entry");
                    return false;
                }
            }
            const auto nested = by_path_.lower_bound(prefix);
            if (nested != by_path_.end() && nested->first.compare(0, prefix.size(), prefix) == 0) {
                set_error(error, "pak entry \"" + entry.path + "\" is a directory of another entry");
                return false;
            }
        }
        if (!by_path_.emplace(entry.path, entries_.size()).second) {
            set_error(error, "pak contains a duplicate path");
            return false;
        }
        by_id_.emplace(std::make_tuple(entry.id.hi, entry.id.lo, static_cast<u32>(entry.kind), entry.sub),
                       entries_.size());
        entries_.push_back(std::move(entry));
    }

    major_ = header.major;
    minor_ = header.minor;
    build_id_ = header.build_id;
    payload_file_offset_ = spec.payload_file_offset;
    return true;
} catch (const std::bad_alloc&) {
    bytes_.clear();
    entries_.clear();
    by_path_.clear();
    by_id_.clear();
    major_ = kPakMajor;
    minor_ = kPakMinor;
    build_id_ = 0;
    index_hash_ = Hash128{};
    strings_hash_ = Hash128{};
    source_path_.clear();
    declared_file_size_ = 0;
    payload_file_offset_ = 0;
    metadata_only_ = false;
    set_error(error, "failed to allocate memory while opening pak");
    return false;
}

const PakEntry* PakReader::find(std::string_view path) const {
    const std::string normalized = normalize_pak_path(path);
    if (normalized.empty()) {
        return nullptr;
    }
    const auto found = by_path_.find(normalized);
    if (found == by_path_.end()) {
        return nullptr;
    }
    return &entries_[found->second];
}

const PakEntry* PakReader::find(const AssetId& id, ProductKind kind, u32 sub) const {
    if (!id.valid()) {
        return nullptr;
    }
    const auto found = by_id_.find(std::make_tuple(id.hi, id.lo, static_cast<u32>(kind), sub));
    if (found == by_id_.end()) {
        return nullptr;
    }
    return &entries_[found->second];
}

bool PakReader::read(const PakEntry& entry, std::vector<u8>& bytes, std::string* error) const {
    bytes.clear();
    if (entry.codec == PakCodec::ZstdDelta) {
        set_error(error, "pak entry \"" + entry.path + "\" is a delta product and requires a base layer");
        return false;
    }
    return read_with_base(entry, {}, bytes, error);
}

bool PakReader::read_with_base(const PakEntry& entry, std::span<const u8> base, std::vector<u8>& bytes,
                               std::string* error) const {
    bytes.clear();
    // In v1 mode bytes_.size() is the declared file size, so this check is
    // unchanged. In metadata-only mode the resident buffer is compact, so the
    // bounds come from the full size recorded at open time.
    const u64 file_size = metadata_only_ ? declared_file_size_ : static_cast<u64>(bytes_.size());
    if (entry.offset < kPakHeaderSize || entry.offset > file_size ||
        entry.stored_size > file_size - entry.offset) {
        set_error(error, "pak entry \"" + entry.path + "\" is outside the file");
        return false;
    }
    if (entry.raw_size > kPakMaxRawSize) {
        set_error(error, "pak entry \"" + entry.path + "\" exceeds the raw size limit");
        return false;
    }

    std::vector<u8> raw;
    try {
        raw.resize(static_cast<usize>(entry.raw_size));
    } catch (const std::bad_alloc&) {
        set_error(error, "failed to allocate " + std::to_string(entry.raw_size) + " bytes for \"" +
                             entry.path + "\"");
        return false;
    }

    // Fetch lazily only when the payload was left on disk. A zero-sized entry
    // never touches the file and behaves exactly as in v1.
    std::vector<u8> fetched;
    std::span<const u8> source;
    if (metadata_only_) {
        if (entry.stored_size != 0 && !read_file_range(source_path_, entry.offset, entry.stored_size,
                                                      fetched, error)) {
            return false;
        }
        source = std::span<const u8>(fetched);
    } else {
        source = std::span<const u8>(bytes_).subspan(static_cast<usize>(entry.offset),
                                                    static_cast<usize>(entry.stored_size));
    }
    if (entry.codec == PakCodec::None) {
        if (entry.stored_size != entry.raw_size) {
            set_error(error, "pak entry \"" + entry.path + "\" has mismatched sizes");
            return false;
        }
        if (!raw.empty()) {
            std::memcpy(raw.data(), source.data(), raw.size());
        }
    } else if (entry.codec == PakCodec::Zstd) {
        const size_t written = ZSTD_decompress(raw.data(), raw.size(), source.data(),
                                               static_cast<size_t>(entry.stored_size));
        if (ZSTD_isError(written) != 0) {
            set_error(error,
                      "zstd decompression failed for \"" + entry.path + "\": " + ZSTD_getErrorName(written));
            return false;
        }
        if (written != entry.raw_size) {
            set_error(error, "pak entry \"" + entry.path + "\" decompressed to an unexpected size");
            return false;
        }
    } else if (entry.codec == PakCodec::ZstdDelta) {
        const std::span<const u8> delta = source;
        DeltaInfo info;
        if (!parse_delta_header(delta, info, error)) {
            return false;
        }
        if (info.raw_size != entry.raw_size) {
            set_error(error, "pak entry \"" + entry.path + "\" delta size mismatch");
            return false;
        }
        if (!apply_delta(base, delta, raw, error)) {
            return false;
        }
    } else {
        set_error(error, "pak entry \"" + entry.path + "\" uses an unknown codec");
        return false;
    }

    if (hash128(raw) != entry.hash) {
        set_error(error, "pak entry \"" + entry.path + "\" hash mismatch");
        return false;
    }
    bytes = std::move(raw);
    return true;
}

bool PakReader::read_path(std::string_view path, std::vector<u8>& bytes, std::string* error) const {
    const PakEntry* entry = find(path);
    if (entry == nullptr) {
        set_error(error, "pak entry not found: " + std::string(path));
        return false;
    }
    return read(*entry, bytes, error);
}

bool PakReader::read_id(const AssetId& id, ProductKind kind, u32 sub, std::vector<u8>& bytes,
                        std::string* error) const {
    const PakEntry* entry = find(id, kind, sub);
    if (entry == nullptr) {
        set_error(error, "pak product not found: " + asset_id_to_string(id) + " kind " +
                             std::to_string(static_cast<u32>(kind)) + " sub " + std::to_string(sub));
        return false;
    }
    return read(*entry, bytes, error);
}

bool PakReader::has_delta_entries() const {
    return std::any_of(entries_.begin(), entries_.end(),
                       [](const PakEntry& entry) { return entry.codec == PakCodec::ZstdDelta; });
}

bool PakReader::verify(std::string* error) const {
    if (has_delta_entries()) {
        set_error(error, "pak contains delta entries; verify through a layered archive");
        return false;
    }
    std::vector<u8> bytes;
    for (const PakEntry& entry : entries_) {
        if (!read(entry, bytes, error)) {
            return false;
        }
    }
    return true;
}

bool extract_pak(const PakReader& reader, const fs::path& root, PakExtractResult& result,
                 const PakExtractOptions& options, std::string* error) {
    result = PakExtractResult{};
    if (root.empty()) {
        set_error(error, "extraction root is empty");
        return false;
    }

    std::error_code code;
    if (fs::exists(root, code)) {
        if (!fs::is_directory(root, code)) {
            set_error(error, "extraction root is not a directory: " + root.string());
            return false;
        }
    } else {
        fs::create_directories(root, code);
        if (code) {
            set_error(error, "failed to create extraction root " + root.string() + ": " + code.message());
            return false;
        }
    }
    const fs::path canonical_root = fs::weakly_canonical(root, code);
    if (code) {
        set_error(error, "failed to resolve extraction root " + root.string() + ": " + code.message());
        return false;
    }

    std::vector<const PakEntry*> selected;
    if (!options.path.empty()) {
        const PakEntry* entry = reader.find(options.path);
        if (entry == nullptr) {
            set_error(error, "pak entry not found: " + options.path);
            return false;
        }
        selected.push_back(entry);
    } else {
        selected.reserve(reader.entries().size());
        for (const PakEntry& entry : reader.entries()) {
            selected.push_back(&entry);
        }
    }

    // Folded archive paths and 8.3 aliases already claimed in a destination
    // directory. A hit means two entries would resolve to one host file.
    std::set<std::string> claimed;
    std::set<std::string> scanned_directories;

    for (const PakEntry* entry : selected) {
        // The reader already enforces this, but extraction is the last point
        // before a host write and must not depend on that invariant.
        const std::string normalized = normalize_pak_path(entry->path);
        if (normalized.empty() || normalized != entry->path) {
            set_error(error, "refusing to extract an unsafe pak path \"" + entry->path + "\"");
            return false;
        }

        std::vector<std::string> components;
        usize start = 0;
        while (start < normalized.size()) {
            usize separator = normalized.find('/', start);
            if (separator == std::string::npos) {
                separator = normalized.size();
            }
            components.push_back(normalized.substr(start, separator - start));
            start = separator + 1;
        }

        std::string relative_parent;
        fs::path directory = canonical_root;
        for (usize index = 0; index + 1 < components.size(); ++index) {
            if (!relative_parent.empty()) {
                relative_parent.push_back('/');
            }
            relative_parent.append(components[index]);
            directory /= components[index];

            const fs::file_status status = fs::symlink_status(directory, code);
            if (code && code != std::errc::no_such_file_or_directory) {
                set_error(error, "failed to inspect extraction directory " + directory.string());
                return false;
            }
            code.clear();
            if (fs::exists(status)) {
                if (is_link_like(directory)) {
                    set_error(error, "refusing to extract through symlinked directory " +
                                         directory.string());
                    return false;
                }
                if (!fs::is_directory(status)) {
                    set_error(error, "extraction path component is not a directory: " +
                                         directory.string());
                    return false;
                }
            } else {
                fs::create_directory(directory, code);
                if (code) {
                    set_error(error, "failed to create " + directory.string() + ": " + code.message());
                    return false;
                }
            }
        }

        const fs::path destination = directory / components.back();
        if (!path_is_within(canonical_root, destination)) {
            set_error(error, "refusing to extract outside the root: \"" + entry->path + "\"");
            return false;
        }

        const std::string parent_key = fold_ascii(relative_parent);
        if (scanned_directories.insert(parent_key).second) {
            if (!register_directory_aliases(directory, relative_parent, claimed, error)) {
                return false;
            }
        }
        if (claimed.count(fold_ascii(normalized)) != 0) {
            set_error(error, "pak path \"" + normalized +
                                 "\" collides with another path or an 8.3 alias on the target "
                                 "filesystem");
            return false;
        }

        const fs::file_status status = fs::symlink_status(destination, code);
        if (code && code != std::errc::no_such_file_or_directory) {
            set_error(error, "failed to inspect extraction target " + destination.string());
            return false;
        }
        code.clear();
        if (fs::exists(status)) {
            if (is_link_like(destination)) {
                set_error(error, "refusing to replace symlink " + destination.string());
                return false;
            }
            if (!fs::is_regular_file(status)) {
                set_error(error, "extraction target is not a regular file: " + destination.string());
                return false;
            }
            if (!options.overwrite) {
                set_error(error, "extraction target already exists: " + destination.string());
                return false;
            }
            // Replacing one link of a hard-linked file would modify the other
            // link, which may live outside the extraction root.
            const u64 links = fs::hard_link_count(destination, code);
            if (!code && links > 1) {
                set_error(error, "refusing to replace hard-linked file " + destination.string());
                return false;
            }
            code.clear();
        }

        std::vector<u8> bytes;
        if (!reader.read(*entry, bytes, error)) {
            return false;
        }
        if (!write_extracted_file(destination, bytes, error)) {
            return false;
        }

        claimed.insert(fold_ascii(normalized));
        const std::string alias = short_alias_name(destination);
        if (!alias.empty() && !equals_ascii_ci(alias, components.back())) {
            claimed.insert(claim_key(relative_parent, alias));
        }
        ++result.entries;
        result.bytes += bytes.size();
    }
    return true;
}

} // namespace whale::asset
