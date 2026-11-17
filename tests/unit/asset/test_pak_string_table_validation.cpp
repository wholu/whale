#include "whale/asset/Pak.h"
#include "whale/asset/AssetRegistry.h"
#include "test_framework.h"
#include "test_paths.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Opt-in CPU validation
// The fixture
// helpers below are local copies of the valid-pak helpers in test_pak.cpp: the
// tests mutate a valid build_pak() image and repair only its integrity fields.

namespace {

using namespace whale;

std::vector<u8> bytes_of(std::string_view text) {
    return std::vector<u8>(text.begin(), text.end());
}

asset::PakBuildEntry make_entry(const char* path, const char* name, asset::ProductKind kind, u32 sub,
                                std::vector<u8> bytes) {
    asset::PakBuildEntry entry;
    entry.path = path;
    entry.id = asset::make_asset_id(name);
    entry.kind = kind;
    entry.sub = sub;
    entry.bytes = std::move(bytes);
    return entry;
}

u64 read_u64(std::span<const u8> bytes, usize offset) {
    u64 value = 0;
    for (u32 index = 0; index < 8; ++index) {
        value |= static_cast<u64>(bytes[offset + index]) << (index * 8);
    }
    return value;
}

u32 read_u32_at(std::span<const u8> bytes, usize offset) {
    u32 value = 0;
    for (u32 index = 0; index < 4; ++index) {
        value |= static_cast<u32>(bytes[offset + index]) << (index * 8);
    }
    return value;
}

void write_u64_at(std::vector<u8>& bytes, usize offset, u64 value) {
    for (u32 index = 0; index < 8; ++index) {
        bytes[offset + index] = static_cast<u8>(value >> (index * 8));
    }
}

void write_u32_at(std::vector<u8>& bytes, usize offset, u32 value) {
    for (u32 index = 0; index < 4; ++index) {
        bytes[offset + index] = static_cast<u8>(value >> (index * 8));
    }
}

void write_hash_at(std::vector<u8>& bytes, usize offset, const asset::Hash128& hash) {
    for (u32 index = 0; index < 8; ++index) {
        bytes[offset + index] = static_cast<u8>(hash.hi >> (index * 8));
        bytes[offset + 8 + index] = static_cast<u8>(hash.lo >> (index * 8));
    }
}

// Repairs the index/string digests and the build id after a table mutation, so
// the reader reaches the new strict checks instead of an integrity check.
bool reseal_pak_tables(std::vector<u8>& image) {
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

std::filesystem::path unique_directory(const char* label) {
    static std::atomic<unsigned long long> counter{0};
    std::error_code code;
    const std::filesystem::path directory =
        test::process_temp_directory("whale_pak_strict") /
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

void write_file(const std::filesystem::path& path, const std::vector<u8>& bytes) {
    std::error_code code;
    std::filesystem::create_directories(path.parent_path(), code);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

asset::PakOpenOptions strict_options() {
    asset::PakOpenOptions options;
    options.strict_string_table = true;
    return options;
}

std::vector<asset::PakBuildEntry> three_entry_fixture() {
    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(make_entry("data/a.bin", "a", asset::ProductKind::Mesh, 0, bytes_of("alpha")));
    entries.push_back(make_entry("data/b.bin", "b", asset::ProductKind::Texture, 1, bytes_of("beta")));
    entries.push_back(make_entry("shaders/c.spv", "c", asset::ProductKind::Shader, 0, bytes_of("gamma")));
    return entries;
}

} // namespace

TEST_CASE(pak_strict_string_table_accepts_a_valid_image_and_both_open_paths) {
    std::string error;
    const asset::PakBuildResult built = asset::build_pak(three_entry_fixture(), {}, &error);
    REQUIRE(!built.bytes.empty());

    asset::PakReader plain;
    REQUIRE(plain.open(built.bytes, &error));
    asset::PakReader strict;
    REQUIRE(strict.open(built.bytes, strict_options(), &error));
    CHECK(plain.size() == 3);
    CHECK(strict.size() == 3);
    CHECK(strict.entries().size() == 3);
    for (const char* path : {"data/a.bin", "data/b.bin", "shaders/c.spv"}) {
        CHECK(plain.find(path) != nullptr);
        CHECK(strict.find(path) != nullptr);
    }
    CHECK(strict.verify(&error));

    // The same opt-in must also thread through the metadata-only file entry
    // point, which assembles a compact view instead of a full image.
    TemporaryDirectory directory("valid");
    const std::filesystem::path path = directory.path / "valid.whalepak";
    write_file(path, built.bytes);
    asset::PakOpenOptions lazy = strict_options();
    lazy.leave_payload_on_disk = true;
    asset::PakReader metadata_only;
    REQUIRE(metadata_only.open(path, lazy, &error));
    CHECK(metadata_only.size() == 3);
    CHECK(metadata_only.find("data/a.bin") != nullptr);
}

TEST_CASE(pak_strict_string_table_rejects_stranded_blob_byte) {
    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(make_entry("data/a.bin", "a", asset::ProductKind::Mesh, 0, bytes_of("alpha")));
    std::string error;
    asset::PakBuildResult built = asset::build_pak(entries, {}, &error);
    REQUIRE(!built.bytes.empty());

    std::vector<u8> image = built.bytes;
    const u64 strings_offset = read_u64(image, 40);
    const u64 strings_size = read_u64(image, 48);
    const u64 index_offset = read_u64(image, 24);
    // build_pak() pads the string table to the index alignment; consume exactly
    // one more of those bytes without moving the index.
    REQUIRE(strings_offset + strings_size < index_offset);
    write_u64_at(image, 48, strings_size + 1);
    REQUIRE(reseal_pak_tables(image));

    asset::PakReader plain;
    REQUIRE(plain.open(image, &error));
    CHECK(plain.find("data/a.bin") != nullptr);

    error.clear();
    asset::PakReader strict;
    CHECK(!strict.open(image, strict_options(), &error));
    CHECK(error.find("strict string table") != std::string::npos);
    CHECK(strict.entries().empty());
}

TEST_CASE(pak_strict_string_table_rejects_overlapping_names) {
    // Both paths are 13 bytes. Point the second name at the middle of the first
    // and shrink it so it is still in bounds; repair its path hash and all
    // table digests. Every name header is individually in bounds, but the
    // offset is no longer the running sum and the sizes leave two bytes of
    // the declared strings blob unaccounted for.
    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(make_entry("data/aaaa.bin", "a", asset::ProductKind::Mesh, 0, bytes_of("first")));
    entries.push_back(make_entry("data/bbbb.bin", "b", asset::ProductKind::Texture, 0, bytes_of("second")));
    std::string error;
    const asset::PakBuildResult built = asset::build_pak(entries, {}, &error);
    REQUIRE(!built.bytes.empty());

    std::vector<u8> image = built.bytes;
    const u64 index_offset = read_u64(image, 24);
    const u64 strings_offset = read_u64(image, 40);
    const u32 entry_count = read_u32_at(image, 16);
    REQUIRE(entry_count == 2);
    usize second_record = std::numeric_limits<usize>::max();
    for (u32 i = 0; i < entry_count; ++i) {
        const usize record = static_cast<usize>(index_offset) + i * asset::kPakEntrySize;
        if (read_u32_at(image, record + 80) == 13) {
            second_record = record;
        }
    }
    REQUIRE(second_record != std::numeric_limits<usize>::max());
    write_u32_at(image, second_record + 80, 2);
    write_u32_at(image, second_record + 84, 11);
    const std::string replacement(reinterpret_cast<const char*>(image.data() + strings_offset + 2), 11);
    write_hash_at(image, second_record + 64, asset::hash128(replacement));
    REQUIRE(reseal_pak_tables(image));

    asset::PakReader plain;
    REQUIRE(plain.open(image, &error));
    // The old name is overwritten by the overlapping replacement, so only the
    // replacement is observable on the permissive path.
    REQUIRE(plain.find(replacement) != nullptr);

    error.clear();
    asset::PakReader strict;
    CHECK(!strict.open(image, strict_options(), &error));
    CHECK(error.find("not contiguous") != std::string::npos);
    CHECK(strict.entries().empty());
}

TEST_CASE(pak_strict_string_table_rejects_oversized_single_name) {
    const std::string long_path = "data/" + std::string(5000, 'a') + ".bin";
    REQUIRE(long_path.size() > asset::kPakMaxNameSize);
    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(
        make_entry(long_path.c_str(), "long", asset::ProductKind::Mesh, 0, bytes_of("payload")));
    std::string error;
    const asset::PakBuildResult built = asset::build_pak(entries, {}, &error);
    REQUIRE(!built.bytes.empty());

    // The codec-level default still accepts the image unchanged.
    asset::PakReader plain;
    REQUIRE(plain.open(built.bytes, &error));
    REQUIRE(plain.find(long_path) != nullptr);

    error.clear();
    asset::PakReader strict;
    CHECK(!strict.open(built.bytes, strict_options(), &error));
    CHECK(error.find("per-name limit") != std::string::npos);
    // The header is rejected in the bulk pass, before entry.path.assign().
    CHECK(strict.entries().empty());
    CHECK(strict.size() == 0);
}

TEST_CASE(pak_strict_string_table_rejects_64_bit_overflow_counts) {
    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(make_entry("data/a.bin", "a", asset::ProductKind::Mesh, 0, bytes_of("alpha")));
    std::string error;
    const asset::PakBuildResult built = asset::build_pak(entries, {}, &error);
    REQUIRE(!built.bytes.empty());

    // Declared counts near kPakMaxEntryCount with a ~4 GiB strings blob: the
    // summed byte count clearly overflows a 32-bit budget. The actual image is
    // still tiny, so only the strict pre-flight can reject it safely.
    std::vector<u8> overflowing = built.bytes;
    write_u32_at(overflowing, 16, asset::kPakMaxEntryCount);
    write_u64_at(overflowing, 32, static_cast<u64>(asset::kPakMaxEntryCount) * asset::kPakEntrySize);
    write_u64_at(overflowing, 48, 0xFFFFFFF0ULL);
    asset::PakReader strict;
    CHECK(!strict.open(overflowing, strict_options(), &error));
    CHECK(error.find("strict string table") != std::string::npos);
    CHECK(error.find("codec budget") != std::string::npos);
    CHECK(strict.entries().empty());

    // A smaller total still fails when it exceeds the resident blob, and this
    // guard also runs before any allocation.
    std::vector<u8> oversized_blob = built.bytes;
    write_u64_at(oversized_blob, 48, 8192);
    error.clear();
    CHECK(!strict.open(oversized_blob, strict_options(), &error));
    CHECK(error.find("available image") != std::string::npos);
    CHECK(strict.entries().empty());

    // A declared blob near UINT64_MAX makes even the 64-bit sum overflow.
    std::vector<u8> wrapped = built.bytes;
    write_u32_at(wrapped, 16, asset::kPakMaxEntryCount);
    write_u64_at(wrapped, 48, std::numeric_limits<u64>::max());
    error.clear();
    CHECK(!strict.open(wrapped, strict_options(), &error));
    CHECK(error.find("overflows") != std::string::npos);
    CHECK(strict.entries().empty());

    error.clear();
    asset::PakReader plain;
    CHECK(!plain.open(overflowing, &error));
}

TEST_CASE(pak_strict_string_table_wires_through_asset_registry) {
    const auto fixture = three_entry_fixture();
    std::string error;
    const asset::PakBuildResult built = asset::build_pak(fixture, {}, &error);
    REQUIRE(!built.bytes.empty());

    asset::PakReader off;
    REQUIRE(off.open(built.bytes, &error));
    asset::PakReader on;
    REQUIRE(on.open(built.bytes, strict_options(), &error));
    CHECK(off.size() == on.size());
    const asset::PakEntry* strict_entry = on.find("data/a.bin");
    REQUIRE(strict_entry != nullptr);
    const asset::PakEntry* plain_entry = off.find("data/a.bin");
    REQUIRE(plain_entry != nullptr);
    CHECK(strict_entry->id == plain_entry->id);
    CHECK(strict_entry->path == plain_entry->path);

    // AssetRegistry::mount_pak() opens through a host that opts in to strict
    // validation; a valid image must still expose the same asset count/identity.
    TemporaryDirectory directory("registry");
    const std::filesystem::path pak_path = directory.path / "cooked.whalepak";
    write_file(pak_path, built.bytes);

    asset::AssetRegistry registry;
    REQUIRE(registry.mount_pak(pak_path, 0, &error));
    CHECK(registry.source_count() == 1);
    CHECK(registry.contains("data/a.bin"));
    CHECK(registry.contains("data/b.bin"));
    CHECK(registry.contains("shaders/c.spv"));
    CHECK(!registry.contains("data/missing.bin"));

    const asset::AssetBlobHandle blob = registry.resolve("data/a.bin", &error);
    REQUIRE(blob != nullptr);
    CHECK(blob->bytes == bytes_of("alpha"));
    const asset::AssetBlobHandle by_id =
        registry.resolve(strict_entry->id, strict_entry->kind, strict_entry->sub, &error);
    REQUIRE(by_id != nullptr);
    CHECK(by_id->bytes == blob->bytes);

    asset::AssetId id;
    asset::ProductKind kind = asset::ProductKind::Texture;
    u32 sub = 99;
    REQUIRE(registry.identity("data/a.bin", id, kind, sub));
    CHECK(id == strict_entry->id);
    CHECK(kind == strict_entry->kind);
    CHECK(sub == strict_entry->sub);
}
