// Metadata-only pak indexing,



#include "whale/asset/Pak.h"
#include "test_framework.h"
#include "test_paths.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace whale;

asset::PakBuildEntry make_entry(const char* path, const char* name, std::vector<u8> bytes,
                                bool compress = false) {
    asset::PakBuildEntry entry;
    entry.path = path;
    entry.id = asset::make_asset_id(name);
    entry.kind = asset::ProductKind::Mesh;
    entry.bytes = std::move(bytes);
    entry.compress = compress;
    return entry;
}

std::filesystem::path unique_directory(const char* label) {
    static std::atomic<unsigned long long> counter{0};
    std::error_code code;
    const std::filesystem::path directory =
        test::process_temp_directory("whale_pak_meta") /
        (std::string(label) + "_" + std::to_string(++counter));
    std::filesystem::remove_all(directory, code);
    std::filesystem::create_directories(directory, code);
    return directory;
}

struct TemporaryDirectory {
    std::filesystem::path path;
    explicit TemporaryDirectory(const char* label) : path(unique_directory(label)) {}
    ~TemporaryDirectory() {
        std::error_code code;
        std::filesystem::remove_all(path, code);
    }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
};

void write_image(const std::filesystem::path& path, std::span<const u8> bytes) {
    std::error_code code;
    std::filesystem::create_directories(path.parent_path(), code);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

u64 read_u64(std::span<const u8> bytes, usize offset) {
    u64 value = 0;
    for (u32 index = 0; index < 8; ++index) {
        value |= static_cast<u64>(bytes[offset + index]) << (index * 8);
    }
    return value;
}

void write_u64_at(std::vector<u8>& bytes, usize offset, u64 value) {
    for (u32 index = 0; index < 8; ++index) {
        bytes[offset + index] = static_cast<u8>(value >> (index * 8));
    }
}

void write_hash_at(std::vector<u8>& bytes, usize offset, const asset::Hash128& hash) {
    for (u32 index = 0; index < 8; ++index) {
        bytes[offset + index] = static_cast<u8>(hash.hi >> (index * 8));
        bytes[offset + 8 + index] = static_cast<u8>(hash.lo >> (index * 8));
    }
}

// Recomputes the two table digests and the build id after an index mutation so
// only the entry-level validation can reject the tampered image.
bool reseal_tables(std::vector<u8>& image) {
    if (image.size() < asset::kPakHeaderSize) {
        return false;
    }
    const u64 index_offset = read_u64(image, 24);
    const u64 index_size = read_u64(image, 32);
    const u64 strings_offset = read_u64(image, 40);
    const u64 strings_size = read_u64(image, 48);
    if (index_offset > image.size() || index_size > image.size() - index_offset ||
        strings_offset > image.size() || strings_size > image.size() - strings_offset) {
        return false;
    }
    const std::span<const u8> index(image.data() + static_cast<usize>(index_offset),
                                    static_cast<usize>(index_size));
    const std::span<const u8> strings(image.data() + static_cast<usize>(strings_offset),
                                      static_cast<usize>(strings_size));
    const asset::Hash128 index_hash = asset::hash128(index);
    const asset::Hash128 strings_hash = asset::hash128(strings);
    write_hash_at(image, 72, index_hash);
    write_hash_at(image, 88, strings_hash);
    write_u64_at(image, 64, asset::hash_combine(index_hash, strings_hash).hi);
    return true;
}

std::vector<u8> repeating(u32 seed, usize count) {
    std::vector<u8> bytes(count);
    for (usize index = 0; index < count; ++index) {
        bytes[index] = static_cast<u8>((index * 31 + seed) % 251);
    }
    return bytes;
}

std::vector<asset::PakBuildEntry> sample_entries() {
    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(make_entry("data/a.bin", "a", repeating(1, 64 * 1024)));
    entries.push_back(make_entry("data/b.bin", "b", repeating(2, 48 * 1024)));
    // A compressed entry exercises the lazy zstd path as well.
    std::vector<u8> compressible(32 * 1024, 0x5A);
    entries.push_back(make_entry("data/c.bin", "c", std::move(compressible), true));
    return entries;
}

TEST_CASE(pak_metadata_only_open_indexes_entries_without_resident_payload) {
    TemporaryDirectory temporary("indexes");
    const std::filesystem::path path = temporary.path / "archive.pak";

    std::string error;
    const asset::PakBuildResult built = asset::build_pak(sample_entries(), {}, &error);
    REQUIRE(!built.bytes.empty());
    write_image(path, built.bytes);

    asset::PakReader full;
    REQUIRE(full.open(path, &error));
    CHECK(full.size() == 3);
    CHECK(full.resident_bytes() == built.bytes.size());
    CHECK(full.payload_file_offset() == 0);

    asset::PakReader lazy;
    asset::PakOpenOptions options;
    options.leave_payload_on_disk = true;
    REQUIRE(lazy.open(path, options, &error));
    CHECK(lazy.size() == 3);
    for (const asset::PakBuildEntry& source : sample_entries()) {
        const asset::PakEntry* entry = lazy.find(source.path);
        REQUIRE(entry != nullptr);
        CHECK(entry->hash == asset::hash128(source.bytes));
    }
    // Only the header, path table and index are resident. The bulk data section
    // was never read into the reader's buffer.
    CHECK(lazy.resident_bytes() < built.bytes.size() / 2);
    CHECK(lazy.resident_bytes() < full.resident_bytes());
    CHECK(lazy.verify(&error)); // every entry is fetched lazily and hash-checked
}

TEST_CASE(pak_metadata_only_read_path_is_byte_identical_to_full_read) {
    TemporaryDirectory temporary("identical");
    const std::filesystem::path path = temporary.path / "archive.pak";

    std::string error;
    const asset::PakBuildResult built = asset::build_pak(sample_entries(), {}, &error);
    REQUIRE(!built.bytes.empty());
    write_image(path, built.bytes);

    asset::PakReader full;
    REQUIRE(full.open(path, &error));
    asset::PakReader lazy;
    asset::PakOpenOptions options;
    options.leave_payload_on_disk = true;
    REQUIRE(lazy.open(path, options, &error));

    for (const char* name : {"data/a.bin", "data/b.bin", "data/c.bin"}) {
        std::vector<u8> expected;
        std::vector<u8> actual;
        std::string full_error;
        std::string lazy_error;
        REQUIRE(full.read_path(name, expected, &full_error));
        REQUIRE(lazy.read_path(name, actual, &lazy_error));
        CHECK(actual == expected);
        CHECK(lazy_error == full_error);
    }
}

TEST_CASE(pak_metadata_only_accepts_entry_beyond_resident_bytes_inside_declared_section) {
    TemporaryDirectory temporary("beyond");
    const std::filesystem::path path = temporary.path / "archive.pak";

    std::string error;
    const asset::PakBuildResult built = asset::build_pak(sample_entries(), {}, &error);
    REQUIRE(!built.bytes.empty());
    write_image(path, built.bytes);

    asset::PakReader lazy;
    asset::PakOpenOptions options;
    options.leave_payload_on_disk = true;
    REQUIRE(lazy.open(path, options, &error));
    const asset::PakEntry* last = lazy.find("data/c.bin");
    REQUIRE(last != nullptr);
    // The last blob ends far past the compact metadata buffer, yet the entry
    // validated against the full declared data section and reads correctly.
    CHECK(last->offset + last->stored_size > lazy.resident_bytes());
    std::vector<u8> bytes;
    REQUIRE(lazy.read_path("data/c.bin", bytes, &error));
    CHECK(bytes.size() == last->raw_size);
}

TEST_CASE(pak_metadata_only_rejects_entry_outside_declared_section_like_v1) {
    TemporaryDirectory temporary("outside");
    const std::filesystem::path path = temporary.path / "archive.pak";

    std::string error;
    const asset::PakBuildResult built = asset::build_pak(sample_entries(), {}, &error);
    REQUIRE(!built.bytes.empty());

    // Grow the first entry past the declared end of the data section and repair
    // the table integrity fields so only entry bounds can reject the image.
    std::vector<u8> tampered = built.bytes;
    const u64 index_offset = read_u64(tampered, 24);
    const u64 strings_offset = read_u64(tampered, 40);
    const usize record = static_cast<usize>(index_offset); // first entry record
    const u64 entry_offset = read_u64(tampered, record + 24);
    REQUIRE(entry_offset <= strings_offset);
    write_u64_at(tampered, record + 32, strings_offset - entry_offset + 16);
    REQUIRE(reseal_tables(tampered));
    write_image(path, tampered);

    asset::PakReader full;
    std::string full_error;
    CHECK(!full.open(tampered, &full_error));
    CHECK(full_error.find("truncated") != std::string::npos);

    asset::PakReader lazy;
    asset::PakOpenOptions options;
    options.leave_payload_on_disk = true;
    std::string lazy_error;
    CHECK(!lazy.open(path, options, &lazy_error));
    CHECK(lazy_error == full_error);
}

TEST_CASE(pak_metadata_only_zero_payload_early_out_needs_no_lazy_read) {
    TemporaryDirectory temporary("empty");
    const std::filesystem::path path = temporary.path / "archive.pak";

    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(make_entry("empty/a.bin", "a", {}));
    entries.push_back(make_entry("empty/b.bin", "b", {}));
    std::string error;
    const asset::PakBuildResult built = asset::build_pak(entries, {}, &error);
    REQUIRE(!built.bytes.empty());
    write_image(path, built.bytes);

    asset::PakReader lazy;
    asset::PakOpenOptions options;
    options.leave_payload_on_disk = true;
    REQUIRE(lazy.open(path, options, &error));
    CHECK(lazy.size() == 2);
    CHECK(lazy.payload_file_offset() == 0);
    CHECK(lazy.resident_bytes() >= asset::kPakHeaderSize);
    CHECK(lazy.resident_bytes() <= built.bytes.size());

    // Removing the source file proves no lazy read is attempted for entries
    // with a zero-length payload.
    std::error_code code;
    std::filesystem::remove(path, code);
    std::vector<u8> bytes;
    REQUIRE(lazy.read_path("empty/a.bin", bytes, &error));
    CHECK(bytes.empty());
}

TEST_CASE(pak_span_overload_ignores_payload_option_and_keeps_v1_view) {
    TemporaryDirectory temporary("span");
    const std::filesystem::path path = temporary.path / "archive.pak";

    std::string error;
    const asset::PakBuildResult built = asset::build_pak(sample_entries(), {}, &error);
    REQUIRE(!built.bytes.empty());
    write_image(path, built.bytes);

    asset::PakReader memory;
    REQUIRE(memory.open(built.bytes, &error));
    CHECK(memory.payload_file_offset() == 0);
    CHECK(memory.resident_bytes() == built.bytes.size());

    asset::PakReader default_path;
    REQUIRE(default_path.open(path, &error));
    CHECK(default_path.payload_file_offset() == 0);
    CHECK(default_path.resident_bytes() == built.bytes.size());
    std::vector<u8> from_memory;
    std::vector<u8> from_path;
    REQUIRE(memory.read_path("data/a.bin", from_memory, &error));
    REQUIRE(default_path.read_path("data/a.bin", from_path, &error));
    CHECK(from_memory == from_path);
}

TEST_CASE(pak_metadata_only_reports_payload_file_offset) {
    TemporaryDirectory temporary("offset");
    const std::filesystem::path path = temporary.path / "archive.pak";

    std::string error;
    const asset::PakBuildResult built = asset::build_pak(sample_entries(), {}, &error);
    REQUIRE(!built.bytes.empty());
    write_image(path, built.bytes);

    asset::PakReader lazy;
    asset::PakOpenOptions options;
    options.leave_payload_on_disk = true;
    REQUIRE(lazy.open(path, options, &error));
    CHECK(lazy.payload_file_offset() == asset::kPakHeaderSize);
    for (const asset::PakEntry& entry : lazy.entries()) {
        CHECK(entry.offset >= lazy.payload_file_offset());
    }
}

} // namespace
