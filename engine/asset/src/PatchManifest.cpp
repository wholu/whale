#include "whale/asset/PatchManifest.h"

#include "whale/asset/Pak.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace whale::asset {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

void write_u32(std::vector<u8>& bytes, u32 value) {
    for (u32 index = 0; index < 4; ++index) {
        bytes.push_back(static_cast<u8>(value >> (index * 8)));
    }
}

void write_u64(std::vector<u8>& bytes, u64 value) {
    for (u32 index = 0; index < 8; ++index) {
        bytes.push_back(static_cast<u8>(value >> (index * 8)));
    }
}

void write_hash(std::vector<u8>& bytes, const Hash128& hash) {
    write_u64(bytes, hash.hi);
    write_u64(bytes, hash.lo);
}

void write_string(std::vector<u8>& bytes, std::string_view text) {
    write_u32(bytes, static_cast<u32>(text.size()));
    bytes.insert(bytes.end(), text.begin(), text.end());
}

[[nodiscard]] u16 read_u16(std::span<const u8> bytes, usize offset) {
    return static_cast<u16>(bytes[offset]) | static_cast<u16>(bytes[offset + 1]) << 8;
}

[[nodiscard]] u32 read_u32(std::span<const u8> bytes, usize offset) {
    u32 value = 0;
    for (u32 index = 0; index < 4; ++index) {
        value |= static_cast<u32>(bytes[offset + index]) << (index * 8);
    }
    return value;
}

[[nodiscard]] u64 read_u64(std::span<const u8> bytes, usize offset) {
    u64 value = 0;
    for (u32 index = 0; index < 8; ++index) {
        value |= static_cast<u64>(bytes[offset + index]) << (index * 8);
    }
    return value;
}

[[nodiscard]] Hash128 read_hash(std::span<const u8> bytes, usize offset) {
    return Hash128{read_u64(bytes, offset), read_u64(bytes, offset + 8)};
}

struct Cursor {
    std::span<const u8> bytes;
    usize offset = 0;
    std::string* error = nullptr;

    [[nodiscard]] bool need(usize count) {
        if (count > bytes.size() - offset) {
            set_error(error, "patch manifest payload is truncated");
            return false;
        }
        return true;
    }

    [[nodiscard]] bool u32_value(u32& value) {
        if (!need(4)) {
            return false;
        }
        value = read_u32(bytes, offset);
        offset += 4;
        return true;
    }

    [[nodiscard]] bool u64_value(u64& value) {
        if (!need(8)) {
            return false;
        }
        value = read_u64(bytes, offset);
        offset += 8;
        return true;
    }

    [[nodiscard]] bool hash_value(Hash128& value) {
        if (!need(16)) {
            return false;
        }
        value = read_hash(bytes, offset);
        offset += 16;
        return true;
    }

    [[nodiscard]] bool string_value(std::string& value) {
        u32 length = 0;
        if (!u32_value(length)) {
            return false;
        }
        if (!need(length)) {
            return false;
        }
        value.assign(reinterpret_cast<const char*>(bytes.data() + offset), length);
        offset += length;
        return true;
    }
};

[[nodiscard]] bool valid_kind(ProductKind kind) {
    return product_kind_is_valid(static_cast<u32>(kind));
}

[[nodiscard]] bool compare_change_path(const PatchChange& a, const PatchChange& b) {
    return a.path < b.path;
}

[[nodiscard]] bool compare_removal_path(const PatchRemoval& a, const PatchRemoval& b) {
    return a.path < b.path;
}

} // namespace

std::vector<u8> encode_patch_manifest(PatchManifest& manifest, std::string* error) {
    manifest.major = kPatchMajor;
    manifest.minor = kPatchMinor;
    if (manifest.sequence == 0) {
        set_error(error, "patch manifest sequence must be at least 1");
        return {};
    }
    if (manifest.package.size() > 0xFFFFFFFFULL || manifest.platform.size() > 0xFFFFFFFFULL) {
        set_error(error, "patch manifest string is too large");
        return {};
    }
    std::sort(manifest.changes.begin(), manifest.changes.end(), compare_change_path);
    std::sort(manifest.removals.begin(), manifest.removals.end(), compare_removal_path);

    std::set<std::string> paths;
    for (const PatchChange& change : manifest.changes) {
        const std::string normalized = normalize_pak_path(change.path);
        if (normalized.empty() || normalized != change.path) {
            set_error(error, "invalid patch change path \"" + change.path + "\"");
            return {};
        }
        if (!change.id.valid()) {
            set_error(error, "patch change \"" + change.path + "\" has an invalid asset id");
            return {};
        }
        if (!valid_kind(change.kind)) {
            set_error(error, "patch change \"" + change.path + "\" has an invalid product kind");
            return {};
        }
        if (!paths.insert(change.path).second) {
            set_error(error, "patch manifest has a duplicate path \"" + change.path + "\"");
            return {};
        }
    }
    for (const PatchRemoval& removal : manifest.removals) {
        const std::string normalized = normalize_pak_path(removal.path);
        if (normalized.empty() || normalized != removal.path) {
            set_error(error, "invalid patch removal path \"" + removal.path + "\"");
            return {};
        }
        if (!removal.id.valid()) {
            set_error(error, "patch removal \"" + removal.path + "\" has an invalid asset id");
            return {};
        }
        if (!valid_kind(removal.kind)) {
            set_error(error, "patch removal \"" + removal.path + "\" has an invalid product kind");
            return {};
        }
        if (!paths.insert(removal.path).second) {
            set_error(error, "patch manifest has a duplicate path \"" + removal.path + "\"");
            return {};
        }
    }

    std::vector<u8> payload;
    write_u64(payload, manifest.sequence);
    write_u64(payload, manifest.base_build_id);
    write_u64(payload, manifest.pak_build_id);
    write_hash(payload, manifest.pak_digest);
    write_hash(payload, manifest.parent_chain_hash);
    write_string(payload, manifest.package);
    write_string(payload, manifest.platform);
    write_u32(payload, static_cast<u32>(manifest.changes.size()));
    write_u32(payload, static_cast<u32>(manifest.removals.size()));
    for (const PatchChange& change : manifest.changes) {
        write_string(payload, change.path);
        write_u64(payload, change.id.hi);
        write_u64(payload, change.id.lo);
        write_u32(payload, static_cast<u32>(change.kind));
        write_u32(payload, change.sub);
        write_u32(payload, change.delta ? 1u : 0u);
        write_u32(payload, 0);
        write_u64(payload, change.raw_size);
        write_hash(payload, change.product_hash);
    }
    for (const PatchRemoval& removal : manifest.removals) {
        write_string(payload, removal.path);
        write_u64(payload, removal.id.hi);
        write_u64(payload, removal.id.lo);
        write_u32(payload, static_cast<u32>(removal.kind));
        write_u32(payload, removal.sub);
    }

    manifest.chain_hash = hash128(payload);

    std::vector<u8> file(kPatchHeaderSize, 0);
    std::memcpy(file.data(), kPatchManifestMagic.data(), kPatchManifestMagic.size());
    file[8] = static_cast<u8>(manifest.major);
    file[9] = static_cast<u8>(manifest.major >> 8);
    file[10] = static_cast<u8>(manifest.minor);
    file[11] = static_cast<u8>(manifest.minor >> 8);
    const auto put_u64 = [&file](usize offset, u64 value) {
        for (u32 index = 0; index < 8; ++index) {
            file[offset + index] = static_cast<u8>(value >> (index * 8));
        }
    };
    put_u64(16, payload.size());
    put_u64(24, manifest.chain_hash.hi);
    put_u64(32, manifest.chain_hash.lo);
    put_u64(40, kPatchHeaderSize + payload.size());
    file.insert(file.end(), payload.begin(), payload.end());
    return file;
}

bool parse_patch_manifest(std::span<const u8> bytes, PatchManifest& manifest, std::string* error) {
    manifest = PatchManifest{};
    if (bytes.size() < kPatchHeaderSize) {
        set_error(error, "patch manifest is smaller than its header");
        return false;
    }
    if (std::memcmp(bytes.data(), kPatchManifestMagic.data(), kPatchManifestMagic.size()) != 0) {
        set_error(error, "patch manifest magic mismatch");
        return false;
    }
    const u16 major = read_u16(bytes, 8);
    const u16 minor = read_u16(bytes, 10);
    if (major != kPatchMajor) {
        set_error(error, "unsupported patch manifest major version " + std::to_string(major));
        return false;
    }
    if (minor > kPatchMinor) {
        set_error(error, "unsupported patch manifest minor version " + std::to_string(minor));
        return false;
    }
    if (read_u32(bytes, 12) != 0) {
        set_error(error, "patch manifest flags are invalid");
        return false;
    }
    for (usize index = 48; index < kPatchHeaderSize; ++index) {
        if (bytes[index] != 0) {
            set_error(error, "patch manifest reserved fields are not zero");
            return false;
        }
    }
    const u64 payload_size = read_u64(bytes, 16);
    const Hash128 payload_hash = read_hash(bytes, 24);
    const u64 file_size = read_u64(bytes, 40);
    if (file_size != bytes.size() || payload_size != bytes.size() - kPatchHeaderSize) {
        set_error(error, "patch manifest size does not match its header");
        return false;
    }
    const std::span<const u8> payload = bytes.subspan(kPatchHeaderSize);
    if (hash128(payload) != payload_hash) {
        set_error(error, "patch manifest payload hash mismatch");
        return false;
    }

    manifest.major = major;
    manifest.minor = minor;
    manifest.chain_hash = payload_hash;
    Cursor cursor{payload, 0, error};
    u32 change_count = 0;
    u32 removal_count = 0;
    if (!cursor.u64_value(manifest.sequence) || !cursor.u64_value(manifest.base_build_id) ||
        !cursor.u64_value(manifest.pak_build_id) || !cursor.hash_value(manifest.pak_digest) ||
        !cursor.hash_value(manifest.parent_chain_hash) || !cursor.string_value(manifest.package) ||
        !cursor.string_value(manifest.platform) || !cursor.u32_value(change_count) ||
        !cursor.u32_value(removal_count)) {
        return false;
    }
    if (manifest.sequence == 0) {
        set_error(error, "patch manifest sequence must be at least 1");
        return false;
    }
    // Every record needs at least one path-length field, so these bounds keep a
    // corrupt count from requesting a huge allocation.
    if (change_count > payload.size() || removal_count > payload.size()) {
        set_error(error, "patch manifest record counts are invalid");
        return false;
    }
    manifest.changes.reserve(change_count);
    manifest.removals.reserve(removal_count);
    std::set<std::string> paths;
    for (u32 index = 0; index < change_count; ++index) {
        PatchChange change;
        u32 kind = 0;
        u32 delta = 0;
        u32 reserved = 0;
        if (!cursor.string_value(change.path) || !cursor.u64_value(change.id.hi) ||
            !cursor.u64_value(change.id.lo) || !cursor.u32_value(kind) || !cursor.u32_value(change.sub) ||
            !cursor.u32_value(delta) || !cursor.u32_value(reserved) ||
            !cursor.u64_value(change.raw_size) || !cursor.hash_value(change.product_hash)) {
            return false;
        }
        if (normalize_pak_path(change.path) != change.path || change.path.empty()) {
            set_error(error, "patch change path is not normalized");
            return false;
        }
        if (!change.id.valid() || !product_kind_is_valid(kind)) {
            set_error(error, "patch change has an invalid identity");
            return false;
        }
        if (delta > 1 || reserved != 0) {
            set_error(error, "patch change flags are invalid");
            return false;
        }
        change.kind = static_cast<ProductKind>(kind);
        change.delta = delta != 0;
        if (!paths.insert(change.path).second) {
            set_error(error, "patch manifest has a duplicate path \"" + change.path + "\"");
            return false;
        }
        manifest.changes.push_back(std::move(change));
    }
    for (u32 index = 0; index < removal_count; ++index) {
        PatchRemoval removal;
        u32 kind = 0;
        if (!cursor.string_value(removal.path) || !cursor.u64_value(removal.id.hi) ||
            !cursor.u64_value(removal.id.lo) || !cursor.u32_value(kind) || !cursor.u32_value(removal.sub)) {
            return false;
        }
        if (normalize_pak_path(removal.path) != removal.path || removal.path.empty()) {
            set_error(error, "patch removal path is not normalized");
            return false;
        }
        if (!removal.id.valid() || !product_kind_is_valid(kind)) {
            set_error(error, "patch removal has an invalid identity");
            return false;
        }
        removal.kind = static_cast<ProductKind>(kind);
        if (!paths.insert(removal.path).second) {
            set_error(error, "patch manifest has a duplicate path \"" + removal.path + "\"");
            return false;
        }
        manifest.removals.push_back(std::move(removal));
    }
    if (cursor.offset != payload.size()) {
        set_error(error, "patch manifest has trailing payload data");
        return false;
    }
    return true;
}

bool validate_patch_chain(std::span<const PatchManifest> chain, u64 base_build_id, std::string* error) {
    Hash128 parent;
    u64 expected_base = base_build_id;
    const std::string* package = nullptr;
    const std::string* platform = nullptr;
    for (usize index = 0; index < chain.size(); ++index) {
        const PatchManifest& manifest = chain[index];
        if (manifest.sequence != index + 1) {
            set_error(error, "patch chain sequence " + std::to_string(manifest.sequence) +
                                 " is not " + std::to_string(index + 1));
            return false;
        }
        if (manifest.base_build_id != expected_base) {
            set_error(error, "patch chain layer " + std::to_string(index + 1) +
                                 " applies to the wrong base build");
            return false;
        }
        if (manifest.parent_chain_hash != parent) {
            set_error(error, "patch chain layer " + std::to_string(index + 1) +
                                 " has a mismatched parent hash");
            return false;
        }
        if (manifest.changes.empty() && manifest.removals.empty()) {
            set_error(error, "patch chain layer " + std::to_string(index + 1) + " has no changes");
            return false;
        }
        if (index == 0) {
            package = &manifest.package;
            platform = &manifest.platform;
        } else if (manifest.package != *package || manifest.platform != *platform) {
            set_error(error, "patch chain package or platform changed mid-chain");
            return false;
        }
        parent = manifest.chain_hash;
        expected_base = manifest.pak_build_id;
    }
    return true;
}

const PatchChange* find_patch_change(const PatchManifest& manifest, std::string_view path) {
    for (const PatchChange& change : manifest.changes) {
        if (change.path == path) {
            return &change;
        }
    }
    return nullptr;
}

bool patch_removes_path(const PatchManifest& manifest, std::string_view path) {
    return std::any_of(manifest.removals.begin(), manifest.removals.end(),
                       [path](const PatchRemoval& removal) { return removal.path == path; });
}

} // namespace whale::asset
