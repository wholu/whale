#include "whale/asset/Pak.h"
#include "whale/safety/Safety.h"
#include "test_framework.h"
#include "test_paths.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {

using namespace whale;

std::vector<u8> bytes_of(std::string_view text) {
    return std::vector<u8>(text.begin(), text.end());
}

asset::PakBuildEntry make_entry(const char* path, const char* name, asset::ProductKind kind, u32 sub,
                                std::vector<u8> bytes, bool compress = false, u32 align = 0) {
    asset::PakBuildEntry entry;
    entry.path = path;
    entry.id = asset::make_asset_id(name);
    entry.kind = kind;
    entry.sub = sub;
    entry.bytes = std::move(bytes);
    entry.compress = compress;
    entry.align = align;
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

// Rewrites one path-table string in an otherwise valid image and repairs its
// path hash, table digests, and build id. The reader must still reject hostile
// paths even when the archive integrity fields are consistent.
bool rewrite_entry_path(std::vector<u8>& image, u32 entry_index, std::string_view replacement) {
    if (image.size() < asset::kPakHeaderSize) {
        return false;
    }
    const std::span<const u8> header(image.data(), asset::kPakHeaderSize);
    const u64 index_offset = read_u64(header, 24);
    const u64 strings_offset = read_u64(header, 40);
    const u64 strings_size = read_u64(header, 48);
    const u32 entry_count = read_u32_at(header, 16);
    if (entry_index >= entry_count || index_offset > image.size() || strings_offset > image.size()) {
        return false;
    }
    const usize record = static_cast<usize>(index_offset) + static_cast<usize>(entry_index) * asset::kPakEntrySize;
    if (record + asset::kPakEntrySize > image.size()) {
        return false;
    }
    const u32 name_offset = read_u32_at(image, record + 80);
    const u32 name_size = read_u32_at(image, record + 84);
    if (name_offset > strings_size || name_size > strings_size - name_offset ||
        replacement.size() != name_size || strings_offset + name_offset + name_size > image.size()) {
        return false;
    }
    std::memcpy(image.data() + strings_offset + name_offset, replacement.data(), replacement.size());
    write_hash_at(image, record + 64, asset::hash128(replacement));
    return reseal_pak_tables(image);
}

std::filesystem::path unique_directory(const char* label) {
    static std::atomic<unsigned long long> counter{0};
    std::error_code code;
    const std::filesystem::path directory =
        test::process_temp_directory("whale_pak1") /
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

void write_file(const std::filesystem::path& path, std::string_view text) {
    std::error_code code;
    std::filesystem::create_directories(path.parent_path(), code);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return {};
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        return {};
    }
    file.seekg(0, std::ios::beg);
    std::string text(static_cast<usize>(size), '\0');
    if (!text.empty()) {
        file.read(text.data(), size);
    }
    return text;
}

[[nodiscard]] std::string lower_ascii(std::string_view text) {
    std::string folded(text);
    for (char& character : folded) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    return folded;
}

#if defined(_WIN32)
[[nodiscard]] std::string short_alias(const std::filesystem::path& path) {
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
    return std::filesystem::path(buffer).filename().string();
}
#else
[[nodiscard]] std::string short_alias(const std::filesystem::path&) {
    return {};
}
#endif

} // namespace

TEST_CASE(pak_round_trips_and_looks_up_by_path_and_id) {
    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(make_entry("meshes/cube.kmesh", "cube", asset::ProductKind::Mesh, 0,
                                 bytes_of("cube mesh bytes"), false, 64));
    entries.push_back(make_entry("textures/checker.ktx", "checker", asset::ProductKind::Texture, 2,
                                 bytes_of("checker texture bytes")));
    entries.push_back(
        make_entry("shaders/pbr.spv", "pbr", asset::ProductKind::Shader, 0, bytes_of("spirv bytes")));

    std::string error;
    const asset::PakBuildResult built = asset::build_pak(entries, {}, &error);
    REQUIRE(!built.bytes.empty());

    asset::PakReader reader;
    REQUIRE(reader.open(built.bytes, &error));
    CHECK(reader.major() == asset::kPakMajor);
    CHECK(reader.minor() == asset::kPakMinor);
    CHECK(reader.size() == 3);
    CHECK(reader.build_id() != 0);
    CHECK(reader.file_size() == built.bytes.size());

    const asset::PakEntry* cube_path = reader.find("meshes/cube.kmesh");
    REQUIRE(cube_path != nullptr);
    CHECK(cube_path->id == asset::make_asset_id("cube"));
    CHECK(cube_path->kind == asset::ProductKind::Mesh);
    CHECK(cube_path->align == 64);
    CHECK(cube_path->offset % 64 == 0);
    CHECK(cube_path->path_hash == asset::hash128(cube_path->path));
    CHECK(cube_path->codec == asset::PakCodec::None);

    const asset::PakEntry* cube_id = reader.find(asset::make_asset_id("cube"), asset::ProductKind::Mesh, 0);
    CHECK(cube_id == cube_path);
    CHECK(reader.find(asset::make_asset_id("cube"), asset::ProductKind::Mesh, 1) == nullptr);

    std::vector<u8> bytes;
    REQUIRE(reader.read_path("meshes/cube.kmesh", bytes, &error));
    CHECK(bytes == bytes_of("cube mesh bytes"));
    REQUIRE(reader.read_id(asset::make_asset_id("checker"), asset::ProductKind::Texture, 2, bytes, &error));
    CHECK(bytes == bytes_of("checker texture bytes"));
    CHECK(reader.verify(&error));

    // Index entries are sorted by identity and every entry is 16-byte aligned
    // unless it requested a stricter alignment.
    for (usize index = 1; index < reader.entries().size(); ++index) {
        const asset::PakEntry& previous = reader.entries()[index - 1];
        const asset::PakEntry& current = reader.entries()[index];
        CHECK(std::tie(previous.id.hi, previous.id.lo, previous.kind, previous.sub) <
              std::tie(current.id.hi, current.id.lo, current.kind, current.sub));
    }
    for (const asset::PakEntry& entry : reader.entries()) {
        CHECK(entry.offset % entry.align == 0);
    }
}

TEST_CASE(pak_supports_compression_on_and_off) {
    std::vector<u8> compressible;
    for (usize index = 0; index < 8192; ++index) {
        compressible.push_back(static_cast<u8>(index % 7));
    }

    std::string error;
    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(
        make_entry("data/compressible.bin", "compressible", asset::ProductKind::Mesh, 0, compressible, true));
    const asset::PakBuildResult compressed = asset::build_pak(entries, {}, &error);
    REQUIRE(!compressed.bytes.empty());

    asset::PakReader reader;
    REQUIRE(reader.open(compressed.bytes, &error));
    const asset::PakEntry* entry = reader.find("data/compressible.bin");
    REQUIRE(entry != nullptr);
    CHECK(entry->codec == asset::PakCodec::Zstd);
    CHECK(entry->stored_size < entry->raw_size);
    std::vector<u8> bytes;
    REQUIRE(reader.read(*entry, bytes, &error));
    CHECK(bytes == compressible);

    entries[0].compress = false;
    const asset::PakBuildResult plain = asset::build_pak(entries, {}, &error);
    REQUIRE(!plain.bytes.empty());
    REQUIRE(reader.open(plain.bytes, &error));
    entry = reader.find("data/compressible.bin");
    REQUIRE(entry != nullptr);
    CHECK(entry->codec == asset::PakCodec::None);
    CHECK(entry->stored_size == entry->raw_size);
    REQUIRE(reader.read(*entry, bytes, &error));
    CHECK(bytes == compressible);

    // Incompressible or tiny blobs fall back to the uncompressed codec while
    // still round-tripping correctly.
    entries[0].bytes = bytes_of("abc");
    entries[0].compress = true;
    const asset::PakBuildResult tiny = asset::build_pak(entries, {}, &error);
    REQUIRE(!tiny.bytes.empty());
    REQUIRE(reader.open(tiny.bytes, &error));
    entry = reader.find("data/compressible.bin");
    REQUIRE(entry != nullptr);
    CHECK(entry->codec == asset::PakCodec::None);
    REQUIRE(reader.read(*entry, bytes, &error));
    CHECK(bytes == bytes_of("abc"));
}

TEST_CASE(pak_build_is_deterministic_and_sorts_entries) {
    std::vector<asset::PakBuildEntry> first;
    first.push_back(make_entry("z/last.bin", "last", asset::ProductKind::Texture, 0, bytes_of("last")));
    first.push_back(make_entry("a/first.bin", "first", asset::ProductKind::Mesh, 0, bytes_of("first")));
    first.push_back(
        make_entry("m/middle.bin", "middle", asset::ProductKind::Material, 3, bytes_of("middle")));

    std::vector<asset::PakBuildEntry> second = first;
    std::reverse(second.begin(), second.end());

    std::string error;
    const asset::PakBuildResult a = asset::build_pak(first, {}, &error);
    const asset::PakBuildResult b = asset::build_pak(second, {}, &error);
    const asset::PakBuildResult c = asset::build_pak(first, {}, &error);
    REQUIRE(!a.bytes.empty());
    REQUIRE(!b.bytes.empty());
    REQUIRE(!c.bytes.empty());
    CHECK(a.bytes == b.bytes);
    CHECK(a.bytes == c.bytes);
    CHECK(a.digest == b.digest);
    CHECK(a.digest == c.digest);
    CHECK(a.build_id == b.build_id);
}

TEST_CASE(pak_rejects_corrupt_and_truncated_images) {
    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(
        make_entry("meshes/cube.kmesh", "cube", asset::ProductKind::Mesh, 0, bytes_of("cube mesh bytes")));
    entries.push_back(make_entry("textures/checker.ktx", "checker", asset::ProductKind::Texture, 0,
                                 bytes_of("checker texture bytes")));

    std::string error;
    const asset::PakBuildResult built = asset::build_pak(entries, {}, &error);
    REQUIRE(!built.bytes.empty());

    asset::PakReader reader;
    REQUIRE(reader.open(built.bytes, &error));
    const asset::PakEntry* entry = reader.find("meshes/cube.kmesh");
    REQUIRE(entry != nullptr);

    std::vector<u8> corrupt = built.bytes;
    corrupt[0] ^= 0xFF;
    CHECK(!reader.open(corrupt, &error));

    corrupt = built.bytes;
    corrupt[8] = 2; // major
    CHECK(!reader.open(corrupt, &error));

    corrupt = built.bytes;
    corrupt.back() ^= 0x01;
    CHECK(!reader.open(corrupt, &error));

    corrupt = built.bytes;
    const u64 strings_offset = read_u64(corrupt, 40);
    REQUIRE(strings_offset < corrupt.size());
    corrupt[static_cast<usize>(strings_offset)] ^= 0x01;
    CHECK(!reader.open(corrupt, &error));

    corrupt = built.bytes;
    corrupt.pop_back();
    CHECK(!reader.open(corrupt, &error));

    corrupt = built.bytes;
    corrupt.resize(64);
    CHECK(!reader.open(corrupt, &error));

    corrupt = built.bytes;
    corrupt[64] ^= 0x01;
    CHECK(!reader.open(corrupt, &error));

    corrupt = built.bytes;
    write_u32_at(corrupt, 16, asset::kPakMaxEntryCount + 1);
    CHECK(!reader.open(corrupt, &error));

    // A payload flip leaves the index digest intact; open succeeds but the
    // per-entry hash check rejects the blob.
    corrupt = built.bytes;
    REQUIRE(entry->stored_size > 0);
    corrupt[static_cast<usize>(entry->offset)] ^= 0xFF;
    REQUIRE(reader.open(corrupt, &error));
    std::vector<u8> bytes;
    CHECK(!reader.read_path("meshes/cube.kmesh", bytes, &error));
    CHECK(error.find("hash") != std::string::npos);
    CHECK(!reader.verify(&error));
}

TEST_CASE(pak_cpp_reader_and_rust_auditor_agree_on_mutation_corpus) {
    if (!safety::bridge_available()) {
        test::report_skip("pak_cpp_reader_and_rust_auditor_agree_on_mutation_corpus",
                          "Rust safety bridge is disabled");
        return;
    }

    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(make_entry("data/compressed.bin", "compressed", asset::ProductKind::Mesh, 0,
                                 std::vector<u8>(4096, 0x5A), true));

    std::string error;
    const asset::PakBuildResult built = asset::build_pak(entries, {}, &error);
    REQUIRE(!built.bytes.empty());

    std::vector<std::pair<std::string, std::vector<u8>>> corpus;
    corpus.emplace_back("valid", built.bytes);

    auto truncated = built.bytes;
    truncated.resize(asset::kPakHeaderSize - 1);
    corpus.emplace_back("truncated_header", std::move(truncated));

    auto bad_index_offset = built.bytes;
    write_u64_at(bad_index_offset, 24, std::numeric_limits<u64>::max());
    corpus.emplace_back("index_offset_overflow", std::move(bad_index_offset));

    auto excessive_entry_count = built.bytes;
    write_u32_at(excessive_entry_count, 16, std::numeric_limits<u32>::max());
    corpus.emplace_back("entry_count_overflow", std::move(excessive_entry_count));

    auto over_budget_entry_count = built.bytes;
    write_u32_at(over_budget_entry_count, 16, asset::kPakMaxEntryCount + 1);
    corpus.emplace_back("entry_count_over_budget", std::move(over_budget_entry_count));

    const u64 index_offset = read_u64(built.bytes, 24);
    auto invalid_entry_offset = built.bytes;
    write_u64_at(invalid_entry_offset, static_cast<usize>(index_offset) + 24,
                 std::numeric_limits<u64>::max());
    REQUIRE(reseal_pak_tables(invalid_entry_offset));
    corpus.emplace_back("entry_offset_overflow", std::move(invalid_entry_offset));

    auto excessive_raw_size = built.bytes;
    write_u64_at(excessive_raw_size, static_cast<usize>(index_offset) + 40, std::numeric_limits<u64>::max());
    REQUIRE(reseal_pak_tables(excessive_raw_size));
    corpus.emplace_back("raw_size_overflow", std::move(excessive_raw_size));

    auto bad_build_id = built.bytes;
    bad_build_id[64] ^= 0x01;
    corpus.emplace_back("build_id_mismatch", std::move(bad_build_id));

    auto bad_payload = built.bytes;
    const u64 payload_offset = read_u64(bad_payload, static_cast<usize>(index_offset) + 24);
    bad_payload[static_cast<usize>(payload_offset)] ^= 0x80;
    corpus.emplace_back("payload_hash_mismatch", std::move(bad_payload));

    TemporaryDirectory directory("rust_pak_parity");
    const std::filesystem::path candidate = directory.path / "candidate.whalepak";
    for (const auto& [name, image] : corpus) {
        {
            std::ofstream stream(candidate, std::ios::binary | std::ios::trunc);
            REQUIRE(stream.good());
            stream.write(reinterpret_cast<const char*>(image.data()),
                         static_cast<std::streamsize>(image.size()));
            REQUIRE(stream.good());
        }

        asset::PakReader reader;
        std::string cpp_error;
        const bool cpp_valid = reader.open(image, &cpp_error) && reader.verify(&cpp_error);

        safety::Report rust_report;
        (void)safety::audit_bridge(candidate, 4u, rust_report);
        REQUIRE(rust_report.reached_rust);
        CHECK(rust_report.status == safety::Status::Ok || rust_report.status == safety::Status::Invalid);
        CHECK((rust_report.status == safety::Status::Ok) == cpp_valid);
        std::printf("    pak parity: %s\n", name.c_str());
    }
}

TEST_CASE(pak_rejects_missing_paths_and_invalid_builds) {
    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(make_entry("data/one.bin", "one", asset::ProductKind::Mesh, 0, bytes_of("1")));

    std::string error;
    const asset::PakBuildResult built = asset::build_pak(entries, {}, &error);
    REQUIRE(!built.bytes.empty());

    asset::PakReader reader;
    REQUIRE(reader.open(built.bytes, &error));
    CHECK(reader.find("data/missing.bin") == nullptr);
    std::vector<u8> bytes;
    CHECK(!reader.read_path("data/missing.bin", bytes, &error));
    CHECK(error.find("not found") != std::string::npos);
    CHECK(reader.find(asset::make_asset_id("missing"), asset::ProductKind::Mesh, 0) == nullptr);
    CHECK(!reader.read_id(asset::make_asset_id("missing"), asset::ProductKind::Mesh, 0, bytes, &error));

    std::vector<asset::PakBuildEntry> duplicates = entries;
    duplicates.push_back(make_entry("data/one.bin", "other", asset::ProductKind::Mesh, 0, bytes_of("2")));
    CHECK(asset::build_pak(duplicates, {}, &error).bytes.empty());

    duplicates = entries;
    duplicates.push_back(make_entry("data/two.bin", "one", asset::ProductKind::Mesh, 0, bytes_of("2")));
    CHECK(asset::build_pak(duplicates, {}, &error).bytes.empty());

    std::vector<asset::PakBuildEntry> escaped;
    escaped.push_back(make_entry("../escape.bin", "escape", asset::ProductKind::Mesh, 0, bytes_of("x")));
    CHECK(asset::build_pak(escaped, {}, &error).bytes.empty());
}

TEST_CASE(pak_accepts_every_declared_product_kind) {
    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(
        make_entry("meshes/cube.kmesh", "cube", asset::ProductKind::Mesh, 0, bytes_of("cube mesh")));
    // The cooker emits a .kcards product for every mesh by default. The pak and
    // patch readers must accept the same kind range as the cooked manifest.
    entries.push_back(make_entry("glint/cube.kcards", "cube_cards", asset::ProductKind::GlintCards, 0,
                                 bytes_of("card placement")));

    std::string error;
    const asset::PakBuildResult built = asset::build_pak(entries, {}, &error);
    REQUIRE(built.bytes.size() >= asset::kPakHeaderSize);

    asset::PakReader reader;
    REQUIRE(reader.open(built.bytes, &error));
    const asset::PakEntry* cards = reader.find("glint/cube.kcards");
    REQUIRE(cards != nullptr);
    CHECK(cards->kind == asset::ProductKind::GlintCards);
    CHECK(reader.find(asset::make_asset_id("cube_cards"), asset::ProductKind::GlintCards, 0) == cards);
    std::vector<u8> bytes;
    REQUIRE(reader.read(*cards, bytes, &error));
    CHECK(bytes == bytes_of("card placement"));
    CHECK(reader.verify(&error));

    // One past the last declared kind stays invalid.
    entries.push_back(make_entry("data/bogus.bin", "bogus",
                                 static_cast<asset::ProductKind>(asset::kProductKindMax + 1), 0,
                                 bytes_of("bogus")));
    error.clear();
    CHECK(asset::build_pak(entries, {}, &error).bytes.empty());
    CHECK(error.find("product kind") != std::string::npos);
}

TEST_CASE(pak_rejects_duplicate_paths_that_are_not_sort_adjacent) {
    // The index is ordered by (id, kind, sub), so two entries that share a path
    // but not an identity can end up separated by an unrelated entry. The
    // writer must still reject the archive: the reader treats duplicate paths
    // as corruption.
    const auto add = [](std::vector<asset::PakBuildEntry>& entries, const char* path, u64 word,
                        std::string_view payload) {
        asset::PakBuildEntry entry;
        entry.path = path;
        entry.id = asset::AssetId{word, word};
        entry.kind = asset::ProductKind::Mesh;
        entry.bytes = bytes_of(payload);
        entries.push_back(std::move(entry));
    };

    std::vector<asset::PakBuildEntry> entries;
    add(entries, "data/dup.bin", 1, "first");
    add(entries, "data/other.bin", 2, "middle");
    add(entries, "data/dup.bin", 3, "second");

    std::string error;
    CHECK(asset::build_pak(entries, {}, &error).bytes.empty());
    CHECK(error.find("duplicate pak path") != std::string::npos);
}

TEST_CASE(pak_round_trips_a_large_entry) {
    std::vector<u8> large(3 * 1024 * 1024);
    for (usize index = 0; index < large.size(); ++index) {
        large[index] = static_cast<u8>((index * 31 + 7) % 251);
    }

    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(make_entry("data/large.bin", "large", asset::ProductKind::Mesh, 0, large, true));

    std::string error;
    const asset::PakBuildResult built = asset::build_pak(entries, {}, &error);
    REQUIRE(!built.bytes.empty());

    asset::PakReader reader;
    REQUIRE(reader.open(built.bytes, &error));
    const asset::PakEntry* entry = reader.find("data/large.bin");
    REQUIRE(entry != nullptr);
    CHECK(entry->raw_size == large.size());
    CHECK(reader.verify(&error));

    std::vector<u8> bytes;
    REQUIRE(reader.read(*entry, bytes, &error));
    CHECK(bytes == large);
}

TEST_CASE(pak_path_policy_rejects_hostile_names) {
    const std::string nul_path("data/a\0b.bin", 12);
    const std::vector<std::string> rejected = {
        "",
        "/absolute.bin",
        "\\absolute.bin",
        "C:/drive.bin",
        "C:\\drive.bin",
        "c:stream.bin",
        "../escape.bin",
        "data/../escape.bin",
        "data/./escape.bin",
        "data//escape.bin",
        "data/escape.bin/",
        "data\\escape.bin\\",
        "data/escape.bin.",
        "data/escape.bin ",
        "CON",
        "con",
        "CON.txt",
        "data/AUX",
        "data/nul.log",
        "COM1",
        "lpt9.bin",
        "data/a:b.bin",
        "data/a*b.bin",
        "data/a?b.bin",
        "data/a|b.bin",
        "data/a<b.bin",
        "data/a>b.bin",
        "data/a\"b.bin",
        nul_path,
        "data/a\tb.bin",
    };
    for (const std::string& path : rejected) {
        CHECK(asset::normalize_pak_path(path).empty());
        asset::PakBuildEntry entry;
        entry.path = path;
        entry.id = asset::AssetId{1, 1};
        entry.bytes = bytes_of("x");
        std::string error;
        const std::vector<asset::PakBuildEntry> single_entry = {entry};
        CHECK(asset::build_pak(single_entry, {}, &error).bytes.size() < asset::kPakHeaderSize);
        CHECK(!error.empty());
    }

    const std::vector<std::string> accepted = {
        "data/x.bin",
        "dir/sub/file.ktx",
        "a b.txt",
        "a-b_c.1.txt",
        "glint/cube.kcards",
    };
    for (const std::string& path : accepted) {
        CHECK(asset::normalize_pak_path(path) == path);
    }
    CHECK(asset::normalize_pak_path("dir\\sub\\file.ktx") == "dir/sub/file.ktx");
}

TEST_CASE(pak_rejects_case_aliases_and_file_directory_conflicts) {
    const auto add = [](std::vector<asset::PakBuildEntry>& entries, const char* path, u64 id,
                        std::string_view payload) {
        asset::PakBuildEntry entry;
        entry.path = path;
        entry.id = asset::AssetId{id, id};
        entry.kind = asset::ProductKind::Mesh;
        entry.bytes = bytes_of(payload);
        entries.push_back(std::move(entry));
    };

    std::string error;
    std::vector<asset::PakBuildEntry> entries;
    add(entries, "data/a.bin", 1, "first");
    add(entries, "data/A.bin", 2, "second");
    CHECK(asset::build_pak(entries, {}, &error).bytes.size() < asset::kPakHeaderSize);
    CHECK(error.find("case-alias") != std::string::npos);

    entries.clear();
    add(entries, "data/x", 1, "file");
    add(entries, "data/x/y.bin", 2, "nested");
    CHECK(asset::build_pak(entries, {}, &error).bytes.size() < asset::kPakHeaderSize);
    CHECK(error.find("nested") != std::string::npos);

    entries.clear();
    add(entries, "data/x/y.bin", 1, "nested");
    add(entries, "data/x", 2, "file");
    CHECK(asset::build_pak(entries, {}, &error).bytes.size() < asset::kPakHeaderSize);
    CHECK(error.find("directory") != std::string::npos);
}

TEST_CASE(pak_reader_rejects_tampered_path_tables) {
    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(make_entry("data/a.bin", "a", asset::ProductKind::Mesh, 0, bytes_of("first")));
    entries.push_back(make_entry("data/b.bin", "b", asset::ProductKind::Mesh, 0, bytes_of("second")));

    std::string error;
    const asset::PakBuildResult built = asset::build_pak(entries, {}, &error);
    REQUIRE(built.bytes.size() >= asset::kPakHeaderSize);

    asset::PakReader reader;
    REQUIRE(reader.open(built.bytes, &error));

    // Case-only alias: the index and both digests are repaired, so only the
    // path policy can reject this image. Entry order is by identity, not path,
    // so both records are rewritten to make the alias independent of that order.
    std::vector<u8> case_alias = built.bytes;
    REQUIRE(rewrite_entry_path(case_alias, 0, "data/X.bin"));
    REQUIRE(rewrite_entry_path(case_alias, 1, "data/x.bin"));
    CHECK(!reader.open(case_alias, &error));
    CHECK(error.find("case-insensitive") != std::string::npos);

    // Windows device name spliced into a valid archive.
    std::vector<asset::PakBuildEntry> single;
    single.push_back(make_entry("data/xyz.bin", "xyz", asset::ProductKind::Mesh, 0, bytes_of("payload")));
    asset::PakBuildResult one = asset::build_pak(single, {}, &error);
    REQUIRE(one.bytes.size() >= asset::kPakHeaderSize);
    REQUIRE(rewrite_entry_path(one.bytes, 0, "data/CON.bin"));

    std::vector<u8> device_name = one.bytes;
    CHECK(!reader.open(device_name, &error));
    CHECK(error.find("not normalized") != std::string::npos);

    std::vector<u8> ads = one.bytes;
    REQUIRE(rewrite_entry_path(ads, 0, "data/x:z.bin"));
    CHECK(!reader.open(ads, &error));

    std::vector<asset::PakBuildEntry> dot_entry;
    dot_entry.push_back(
        make_entry("data/xyzz.bin", "xyzz", asset::ProductKind::Mesh, 0, bytes_of("payload")));
    asset::PakBuildResult dotted = asset::build_pak(dot_entry, {}, &error);
    REQUIRE(dotted.bytes.size() >= asset::kPakHeaderSize);
    REQUIRE(rewrite_entry_path(dotted.bytes, 0, "data/xyz.bin."));
    CHECK(!reader.open(dotted.bytes, &error));
}

TEST_CASE(pak_extracts_a_tree_atomically) {
    TemporaryDirectory temporary("extract_tree");
    const std::filesystem::path root = temporary.path / "out";

    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(make_entry("data/a.bin", "a", asset::ProductKind::Mesh, 0, bytes_of("alpha")));
    entries.push_back(make_entry("assets/tex/b.ktx", "b", asset::ProductKind::Texture, 0,
                                 bytes_of("beta beta beta"), true));
    entries.push_back(make_entry("top.txt", "top", asset::ProductKind::Shader, 0, bytes_of("top")));

    std::string error;
    const asset::PakBuildResult built = asset::build_pak(entries, {}, &error);
    REQUIRE(built.bytes.size() >= asset::kPakHeaderSize);
    asset::PakReader reader;
    REQUIRE(reader.open(built.bytes, &error));

    asset::PakExtractResult result;
    REQUIRE(asset::extract_pak(reader, root, result, {}, &error));
    CHECK(result.entries == 3);
    CHECK(result.bytes == 5 + 14 + 3);
    CHECK(read_file(root / "data" / "a.bin") == "alpha");
    CHECK(read_file(root / "assets" / "tex" / "b.ktx") == "beta beta beta");
    CHECK(read_file(root / "top.txt") == "top");

    // No temporary siblings survive a successful extraction.
    usize stray = 0;
    for (const std::filesystem::directory_entry& entry :
         std::filesystem::recursive_directory_iterator(root)) {
        if (entry.path().filename().string().find(".whaletmp") != std::string::npos) {
            ++stray;
        }
    }
    CHECK(stray == 0);

    // Existing files are replaced, and the no-overwrite mode leaves them alone.
    write_file(root / "top.txt", "old");
    asset::PakExtractOptions no_overwrite;
    no_overwrite.overwrite = false;
    CHECK(!asset::extract_pak(reader, root, result, no_overwrite, &error));
    CHECK(read_file(root / "top.txt") == "old");
    CHECK(asset::extract_pak(reader, root, result, {}, &error));
    CHECK(read_file(root / "top.txt") == "top");

    // A single-entry extraction uses the same policy.
    asset::PakExtractOptions only;
    only.path = "data/a.bin";
    const std::filesystem::path single_root = temporary.path / "single";
    REQUIRE(asset::extract_pak(reader, single_root, result, only, &error));
    CHECK(result.entries == 1);
    CHECK(read_file(single_root / "data" / "a.bin") == "alpha");
    CHECK(!std::filesystem::exists(single_root / "top.txt"));

    only.path = "data/missing.bin";
    CHECK(!asset::extract_pak(reader, single_root, result, only, &error));
}

TEST_CASE(pak_extract_rejects_symlink_hardlink_and_component_conflicts) {
    TemporaryDirectory temporary("extract_links");
    const std::filesystem::path root = temporary.path / "out";
    const std::filesystem::path outside = temporary.path / "outside";
    std::filesystem::create_directories(root);
    std::filesystem::create_directories(outside);

    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(make_entry("link/evil.bin", "evil", asset::ProductKind::Mesh, 0, bytes_of("evil")));
    entries.push_back(make_entry("linkfile.bin", "linkfile", asset::ProductKind::Mesh, 0,
                                 bytes_of("through link")));
    entries.push_back(make_entry("hard.bin", "hard", asset::ProductKind::Mesh, 0, bytes_of("hard")));
    entries.push_back(make_entry("conflict/child.bin", "child", asset::ProductKind::Mesh, 0,
                                 bytes_of("child")));
    entries.push_back(make_entry("conflict", "conflict", asset::ProductKind::Mesh, 0, bytes_of("file")));

    std::string error;
    // The writer already refuses "conflict" + "conflict/child.bin".
    CHECK(asset::build_pak(entries, {}, &error).bytes.size() < asset::kPakHeaderSize);

    std::vector<asset::PakBuildEntry> linked;
    linked.push_back(entries[0]);
    linked.push_back(entries[1]);
    linked.push_back(entries[2]);
    const asset::PakBuildResult built = asset::build_pak(linked, {}, &error);
    REQUIRE(built.bytes.size() >= asset::kPakHeaderSize);
    asset::PakReader reader;
    REQUIRE(reader.open(built.bytes, &error));
    asset::PakExtractResult result;

    // Symlinked directory inside the root must never be traversed.
    std::error_code code;
    std::filesystem::create_directory_symlink(outside, root / "link", code);
    if (!code) {
        CHECK(!asset::extract_pak(reader, root, result, {}, &error));
        CHECK(error.find("symlink") != std::string::npos);
        CHECK(!std::filesystem::exists(outside / "evil.bin"));
        std::filesystem::remove(root / "link", code);
    }

    // Symlink at the destination itself.
    code.clear();
    write_file(outside / "target.bin", "outside");
    std::filesystem::create_symlink(outside / "target.bin", root / "linkfile.bin", code);
    if (!code) {
        std::vector<asset::PakBuildEntry> file_link;
        file_link.push_back(entries[1]);
        const asset::PakBuildResult link_built = asset::build_pak(file_link, {}, &error);
        REQUIRE(link_built.bytes.size() >= asset::kPakHeaderSize);
        asset::PakReader link_reader;
        REQUIRE(link_reader.open(link_built.bytes, &error));
        CHECK(!asset::extract_pak(link_reader, root, result, {}, &error));
        CHECK(read_file(outside / "target.bin") == "outside");
        std::filesystem::remove(root / "linkfile.bin", code);
    }

    // Replacing one link of a hard-linked file would modify a file outside the
    // root, so it is rejected whenever the host supports hard links.
    code.clear();
    write_file(outside / "source.bin", "outside");
    std::filesystem::create_hard_link(outside / "source.bin", root / "hard.bin", code);
    if (!code) {
        std::vector<asset::PakBuildEntry> hard;
        hard.push_back(entries[2]);
        const asset::PakBuildResult hard_built = asset::build_pak(hard, {}, &error);
        REQUIRE(hard_built.bytes.size() >= asset::kPakHeaderSize);
        asset::PakReader hard_reader;
        REQUIRE(hard_reader.open(hard_built.bytes, &error));
        CHECK(!asset::extract_pak(hard_reader, root, result, {}, &error));
        CHECK(error.find("hard-linked") != std::string::npos);
        CHECK(read_file(outside / "source.bin") == "outside");
        std::filesystem::remove(root / "hard.bin", code);
    }

    // A pre-existing file where the archive needs a directory fails without
    // writing the nested file anywhere else.
    std::vector<asset::PakBuildEntry> nested;
    nested.push_back(make_entry("blocker/child.bin", "child", asset::ProductKind::Mesh, 0,
                                bytes_of("child")));
    const asset::PakBuildResult nested_built = asset::build_pak(nested, {}, &error);
    REQUIRE(nested_built.bytes.size() >= asset::kPakHeaderSize);
    asset::PakReader nested_reader;
    REQUIRE(nested_reader.open(nested_built.bytes, &error));
    write_file(root / "blocker", "not a directory");
    CHECK(!asset::extract_pak(nested_reader, root, result, {}, &error));
    CHECK(read_file(root / "blocker") == "not a directory");
}

TEST_CASE(pak_extract_rejects_short_name_aliases) {
    // 8.3 short-name generation may be disabled on the volume, in which case
    // there is no alias to collide with. When an alias exists it must be
    // detected from the filesystem, not guessed from the path shape.
    TemporaryDirectory temporary("extract_alias");
    const std::filesystem::path root = temporary.path / "out";
    std::filesystem::create_directories(root);
    const std::filesystem::path long_file = root / "longfilename.txt";
    write_file(long_file, "existing");
    const std::string alias = short_alias(long_file);
    if (alias.empty() || lower_ascii(alias) == "longfilename.txt") {
        return;
    }

    std::vector<asset::PakBuildEntry> entries;
    entries.push_back(make_entry(alias.c_str(), "alias", asset::ProductKind::Mesh, 0,
                                 bytes_of("replacement")));
    std::string error;
    const asset::PakBuildResult built = asset::build_pak(entries, {}, &error);
    REQUIRE(built.bytes.size() >= asset::kPakHeaderSize);
    asset::PakReader reader;
    REQUIRE(reader.open(built.bytes, &error));

    asset::PakExtractResult result;
    CHECK(!asset::extract_pak(reader, root, result, {}, &error));
    CHECK(error.find("8.3") != std::string::npos);
    CHECK(read_file(long_file) == "existing");
    CHECK(!std::filesystem::exists(root / alias));
}

TEST_CASE(pak_write_replaces_an_existing_file_and_leaves_no_temp) {
    TemporaryDirectory directory("replace");
    const std::filesystem::path path = directory.path / "nested" / "archive.pak";
    std::string error;
    std::vector<asset::PakBuildEntry> first;
    first.push_back(make_entry("a.txt", "a", asset::ProductKind::Mesh, 0, bytes_of("first")));
    REQUIRE(asset::write_pak(path, first, {}, &error));

    // Writing the same destination again must replace it (not fail on an existing file) and
    // must not leave a temporary sibling behind.
    std::vector<asset::PakBuildEntry> second;
    second.push_back(make_entry("b.txt", "b", asset::ProductKind::Mesh, 0, bytes_of("second")));
    REQUIRE(asset::write_pak(path, second, {}, &error));

    asset::PakReader reader;
    REQUIRE(reader.open(path, &error));
    std::vector<u8> bytes;
    REQUIRE(reader.read_path("b.txt", bytes, &error));
    CHECK(bytes == bytes_of("second"));
    CHECK(reader.find("a.txt") == nullptr);

    std::error_code code;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(directory.path, code)) {
        CHECK(entry.path().filename().string().find(".whaletmp") == std::string::npos);
    }
}
