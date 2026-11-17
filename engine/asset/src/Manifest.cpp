#include "whale/asset/Manifest.h"
#include "whale/core/FormatMagic.h"

#include "whale/asset/Pak.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>

namespace whale::asset {
namespace {

constexpr std::array<u8, 8> kManifestMagic = format::magic_bytes<8>(format::kManifest);

// Untrusted manifests are bounded before any container reserve. Products are
// allowed up to 2 GiB each (the pak reader's per-entry ceiling).
inline constexpr u64 kMaxManifestBytes = 512ull * 1024ull * 1024ull;
inline constexpr u32 kMaxManifestAssets = 1u << 20;
inline constexpr u32 kMaxProductsPerAsset = 1u << 16;
inline constexpr u32 kMaxDependenciesPerAsset = 1u << 20;
inline constexpr u64 kMaxProductBytes = 2ull * 1024ull * 1024ull * 1024ull;
inline constexpr u64 kMaxSourceBytes = 8ull * 1024ull * 1024ull * 1024ull;
inline constexpr usize kMaxPathLength = 4096;
inline constexpr usize kMaxNameLength = 1024;
inline constexpr usize kMaxImporterLength = 128;
inline constexpr usize kMaxToolStringLength = 256;
inline constexpr usize kMaxManifestStringBytes = 64 * 1024;

struct ManifestHeader {
    u8 magic[8] = {};
    u16 major = kManifestMajor;
    u16 minor = kManifestMinor;
    u32 flags = 0;
    u32 package_len = 0;
    u32 asset_count = 0;
    u32 reserved0 = 0;
    u32 reserved1 = 0;
    u64 payload_size = 0;
    u64 payload_hash_hi = 0;
    u64 payload_hash_lo = 0;
    u64 file_size = 0;
};

static_assert(sizeof(ManifestHeader) == 64, "ManifestHeader must stay 64 bytes");

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

// Manifest paths are always relative, forward-slash, and canonical. Rejecting
// (rather than rewriting) keeps a tampered manifest from becoming a traversal
// primitive at every later join. The pak normaliser is the single source of
// truth so a manifest path cannot be legal here and illegal at pack/extract
// time (reserved device names, trailing dots, alternate data streams, ...).
[[nodiscard]] bool valid_relative_path(std::string_view path) {
    if (path.empty() || path.size() > kMaxPathLength) {
        return false;
    }
    return normalize_pak_path(path) == path;
}

[[nodiscard]] bool valid_text(std::string_view text, usize max_length) {
    if (text.size() > max_length) {
        return false;
    }
    for (const char character : text) {
        if (static_cast<unsigned char>(character) < 0x20) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool valid_codec(u32 value) {
    // 0 = none, 1 = zstd, 2 = lz4 (reserved).
    return value <= 2;
}

class Writer {
public:
    void write_u16(u16 value) {
        bytes_.push_back(static_cast<u8>(value));
        bytes_.push_back(static_cast<u8>(value >> 8));
    }
    void write_u32(u32 value) {
        for (u32 index = 0; index < 4; ++index) {
            bytes_.push_back(static_cast<u8>(value >> (index * 8)));
        }
    }
    void write_u64(u64 value) {
        for (u32 index = 0; index < 8; ++index) {
            bytes_.push_back(static_cast<u8>(value >> (index * 8)));
        }
    }
    void write_hash(const Hash128& value) {
        write_u64(value.hi);
        write_u64(value.lo);
    }
    void write_string(const std::string& value) {
        write_u32(static_cast<u32>(value.size()));
        bytes_.insert(bytes_.end(), value.begin(), value.end());
    }
    [[nodiscard]] const std::vector<u8>& bytes() const { return bytes_; }
    [[nodiscard]] std::vector<u8> take() { return std::move(bytes_); }

private:
    std::vector<u8> bytes_;
};

class Reader {
public:
    Reader(std::span<const u8> bytes, std::string* error) : bytes_(bytes), error_(error) {}

    [[nodiscard]] bool ok() const { return ok_; }
    [[nodiscard]] usize position() const { return position_; }
    [[nodiscard]] usize remaining() const { return bytes_.size() - position_; }

    bool read_u16(u16& value) {
        if (!have(2)) {
            return false;
        }
        value = static_cast<u16>(bytes_[position_]) |
                static_cast<u16>(static_cast<u16>(bytes_[position_ + 1]) << 8);
        position_ += 2;
        return true;
    }
    bool read_u32(u32& value) {
        if (!have(4)) {
            return false;
        }
        value = 0;
        for (u32 index = 0; index < 4; ++index) {
            value |= static_cast<u32>(bytes_[position_ + index]) << (index * 8);
        }
        position_ += 4;
        return true;
    }
    bool read_u64(u64& value) {
        if (!have(8)) {
            return false;
        }
        value = 0;
        for (u32 index = 0; index < 8; ++index) {
            value |= static_cast<u64>(bytes_[position_ + index]) << (index * 8);
        }
        position_ += 8;
        return true;
    }
    bool read_hash(Hash128& value) { return read_u64(value.hi) && read_u64(value.lo); }
    bool read_string(std::string& value) {
        u32 length = 0;
        if (!read_u32(length)) {
            return false;
        }
        if (length > kMaxManifestStringBytes || !have(length)) {
            return false;
        }
        value.assign(reinterpret_cast<const char*>(bytes_.data() + position_), length);
        position_ += length;
        return true;
    }

private:
    [[nodiscard]] bool have(usize count) {
        if (!ok_) {
            return false;
        }
        if (count > bytes_.size() - position_) {
            ok_ = false;
            set_error(error_, "cooked manifest is truncated");
            return false;
        }
        return true;
    }

    std::span<const u8> bytes_;
    std::string* error_ = nullptr;
    usize position_ = 0;
    bool ok_ = true;
};

[[nodiscard]] u32 kind_value(ProductKind kind) {
    return static_cast<u32>(kind);
}

[[nodiscard]] bool valid_kind(u32 value) {
    return product_kind_is_valid(value);
}

} // namespace

static std::vector<u8> encode_manifest_impl(const CookedManifest& manifest, bool validate,
                                            std::string* error) {
    const auto fail = [error](std::string message) {
        set_error(error, std::move(message));
        return std::vector<u8>{};
    };
    if (validate) {
        // The encoder must not produce bytes the parser rejects. Mirror the parser's
        // structural rules before writing so a cook fails with a reason instead of
        // emitting a manifest the game cannot load.
        if (!valid_text(manifest.package, kMaxToolStringLength) ||
            !valid_text(manifest.platform, kMaxToolStringLength) ||
            !valid_text(manifest.profile, kMaxToolStringLength) ||
            !valid_text(manifest.cooker, kMaxToolStringLength)) {
            return fail("cooked manifest toolchain string is invalid");
        }
        if (manifest.assets.size() > kMaxManifestAssets) {
            return fail("cooked manifest asset count is too large");
        }
        std::set<std::string> product_paths;
        std::vector<AssetId> ids;
        ids.reserve(manifest.assets.size());
        for (const ManifestAsset& asset : manifest.assets) {
            if (!asset.id.valid() || !valid_text(asset.importer, kMaxImporterLength) ||
                !valid_text(asset.name, kMaxNameLength) || asset.name.empty() || asset.products.empty() ||
                asset.source_size > kMaxSourceBytes || asset.products.size() > kMaxProductsPerAsset ||
                asset.source_dependencies.size() > kMaxDependenciesPerAsset ||
                asset.dependencies.size() > kMaxDependenciesPerAsset) {
                return fail("cooked manifest asset is invalid");
            }
            const bool hlod_proxy = (asset.flags & kManifestAssetFlagHlod) != 0;
            if (asset.source.empty() ? !hlod_proxy : !valid_relative_path(asset.source)) {
                return fail("cooked manifest asset source path is invalid");
            }
            std::set<std::pair<u32, u32>> product_keys;
            std::set<std::string> asset_product_paths;
            for (const ProductInfo& product : asset.products) {
                const u32 kind = static_cast<u32>(product.kind);
                if (!valid_kind(kind) || !valid_codec(product.codec) || product.size == 0 ||
                    product.size > kMaxProductBytes || !valid_relative_path(product.path)) {
                    return fail("cooked manifest product is invalid");
                }
                if (!product_keys.emplace(kind, product.sub).second ||
                    !asset_product_paths.insert(product.path).second ||
                    !product_paths.insert(product.path).second) {
                    return fail("cooked manifest has a duplicate (kind, sub) product or path");
                }
            }
            std::set<std::string> source_paths;
            for (const SourceDependency& dependency : asset.source_dependencies) {
                if (!valid_relative_path(dependency.path) || dependency.size > kMaxSourceBytes ||
                    !source_paths.insert(dependency.path).second) {
                    return fail("cooked manifest source dependency is invalid");
                }
            }
            std::set<std::tuple<u64, u64, u32, u32>> dependency_keys;
            for (const AssetDependency& dependency : asset.dependencies) {
                const u32 kind = static_cast<u32>(dependency.kind);
                if (!valid_kind(kind) ||
                    !dependency_keys.emplace(dependency.id.hi, dependency.id.lo, kind, dependency.sub)
                         .second) {
                    return fail("cooked manifest dependency is invalid");
                }
            }
            ids.push_back(asset.id);
        }
        std::sort(ids.begin(), ids.end());
        if (std::adjacent_find(ids.begin(), ids.end()) != ids.end()) {
            return fail("cooked manifest contains a duplicate asset id");
        }
    }

    Writer payload;
    payload.write_string(manifest.package);
    payload.write_string(manifest.platform);
    payload.write_string(manifest.profile);
    payload.write_string(manifest.cooker);

    for (const ManifestAsset& asset : manifest.assets) {
        payload.write_u64(asset.id.hi);
        payload.write_u64(asset.id.lo);
        payload.write_u64(asset.source_size);
        payload.write_hash(asset.source_hash);
        payload.write_u32(asset.importer_version);
        payload.write_u32(asset.flags);
        payload.write_u32(static_cast<u32>(asset.importer.size()));
        payload.write_u32(static_cast<u32>(asset.name.size()));
        payload.write_u32(static_cast<u32>(asset.source.size()));
        payload.write_u32(static_cast<u32>(asset.products.size()));
        payload.write_u32(static_cast<u32>(asset.source_dependencies.size()));
        payload.write_u32(static_cast<u32>(asset.dependencies.size()));
        payload.write_u32(0);
        payload.write_string(asset.importer);
        payload.write_string(asset.name);
        payload.write_string(asset.source);

        for (const ProductInfo& product : asset.products) {
            payload.write_u32(kind_value(product.kind));
            payload.write_u32(product.sub);
            payload.write_u32(product.codec);
            payload.write_u64(product.size);
            payload.write_hash(product.hash);
            payload.write_u32(static_cast<u32>(product.path.size()));
            payload.write_u32(0);
            payload.write_string(product.path);
        }
        for (const SourceDependency& dependency : asset.source_dependencies) {
            payload.write_u64(dependency.size);
            payload.write_hash(dependency.hash);
            payload.write_u32(static_cast<u32>(dependency.path.size()));
            payload.write_u32(0);
            payload.write_string(dependency.path);
        }
        for (const AssetDependency& dependency : asset.dependencies) {
            payload.write_u64(dependency.id.hi);
            payload.write_u64(dependency.id.lo);
            payload.write_u32(kind_value(dependency.kind));
            payload.write_u32(dependency.sub);
        }
    }

    const std::vector<u8>& body = payload.bytes();
    if (body.size() + sizeof(ManifestHeader) > kMaxManifestBytes) {
        return fail("cooked manifest exceeds the size budget");
    }
    const Hash128 body_hash = hash128(body);

    ManifestHeader header;
    header = {};
    std::memcpy(header.magic, kManifestMagic.data(), sizeof(header.magic));
    header.major = kManifestMajor;
    header.minor = kManifestMinor;
    header.package_len = static_cast<u32>(manifest.package.size());
    header.asset_count = static_cast<u32>(manifest.assets.size());
    header.payload_size = body.size();
    header.payload_hash_hi = body_hash.hi;
    header.payload_hash_lo = body_hash.lo;
    header.file_size = sizeof(header) + body.size();

    std::vector<u8> bytes(sizeof(header) + body.size());
    std::memcpy(bytes.data(), &header, sizeof(header));
    std::memcpy(bytes.data() + sizeof(header), body.data(), body.size());
    if (error != nullptr) {
        error->clear();
    }
    return bytes;
}

std::vector<u8> encode_manifest(const CookedManifest& manifest, std::string* error) {
    return encode_manifest_impl(manifest, true, error);
}

std::vector<u8> encode_manifest_unchecked(const CookedManifest& manifest, std::string* error) {
    return encode_manifest_impl(manifest, false, error);
}

bool parse_manifest(std::span<const u8> bytes, CookedManifest& manifest, std::string* error) {
    manifest = CookedManifest{};

    if (bytes.size() < sizeof(ManifestHeader)) {
        set_error(error, "cooked manifest is smaller than its header");
        return false;
    }
    if (static_cast<u64>(bytes.size()) > kMaxManifestBytes) {
        set_error(error, "cooked manifest exceeds the size budget");
        return false;
    }

    ManifestHeader header;
    std::memcpy(&header, bytes.data(), sizeof(header));

    if (std::memcmp(header.magic, kManifestMagic.data(), sizeof(header.magic)) != 0) {
        set_error(error, "cooked manifest magic mismatch");
        return false;
    }
    if (header.major != kManifestMajor) {
        set_error(error, "unsupported cooked manifest major version " + std::to_string(header.major));
        return false;
    }
    if (header.minor > kManifestMinor) {
        set_error(error, "unsupported cooked manifest minor version " + std::to_string(header.minor));
        return false;
    }
    if (header.file_size != bytes.size()) {
        set_error(error, "cooked manifest file size mismatch");
        return false;
    }
    if (header.payload_size > bytes.size() - sizeof(header)) {
        set_error(error, "cooked manifest payload is truncated");
        return false;
    }
    if (header.payload_size != bytes.size() - sizeof(header)) {
        set_error(error, "cooked manifest has trailing bytes");
        return false;
    }

    const std::span<const u8> payload = bytes.subspan(sizeof(header));
    const Hash128 stored{header.payload_hash_hi, header.payload_hash_lo};
    if (hash128(payload) != stored) {
        set_error(error, "cooked manifest payload hash mismatch");
        return false;
    }

    Reader reader(payload, error);
    manifest.major = header.major;
    manifest.minor = header.minor;
    if (!reader.read_string(manifest.package) || !reader.read_string(manifest.platform) ||
        !reader.read_string(manifest.profile) || !reader.read_string(manifest.cooker)) {
        return false;
    }
    if (!valid_text(manifest.package, kMaxToolStringLength) ||
        !valid_text(manifest.platform, kMaxToolStringLength) ||
        !valid_text(manifest.profile, kMaxToolStringLength) ||
        !valid_text(manifest.cooker, kMaxToolStringLength)) {
        set_error(error, "cooked manifest toolchain string is invalid");
        return false;
    }
    if (manifest.package.size() != header.package_len) {
        set_error(error, "cooked manifest package length disagrees with its header");
        return false;
    }

    // A fixed asset record is 72 bytes before its strings. Keep declared counts
    // below both the payload size and an absolute ceiling so a corrupt file
    // cannot force a huge allocation.
    if (header.asset_count > kMaxManifestAssets || header.asset_count > payload.size() / 72 + 1) {
        set_error(error, "cooked manifest asset count is implausible");
        return false;
    }
    manifest.assets.resize(header.asset_count);
    std::set<std::string> product_paths;
    for (ManifestAsset& asset : manifest.assets) {
        u32 importer_len = 0;
        u32 name_len = 0;
        u32 source_len = 0;
        u32 product_count = 0;
        u32 source_dep_count = 0;
        u32 asset_dep_count = 0;
        [[maybe_unused]] u32 reserved = 0;

        if (!reader.read_u64(asset.id.hi) || !reader.read_u64(asset.id.lo) ||
            !reader.read_u64(asset.source_size) || !reader.read_hash(asset.source_hash) ||
            !reader.read_u32(asset.importer_version) || !reader.read_u32(asset.flags) ||
            !reader.read_u32(importer_len) || !reader.read_u32(name_len) || !reader.read_u32(source_len) ||
            !reader.read_u32(product_count) || !reader.read_u32(source_dep_count) ||
            !reader.read_u32(asset_dep_count) || !reader.read_u32(reserved) ||
            !reader.read_string(asset.importer) || !reader.read_string(asset.name) ||
            !reader.read_string(asset.source)) {
            return false;
        }
        if (asset.importer.size() != importer_len || asset.name.size() != name_len ||
            asset.source.size() != source_len) {
            set_error(error, "cooked manifest string length mismatch");
            return false;
        }
        // HLOD proxies are generated from other manifest entries and have no
        // single source file; every other importer must name one.
        const bool hlod_proxy = (asset.flags & kManifestAssetFlagHlod) != 0;
        if (!valid_text(asset.importer, kMaxImporterLength) || !valid_text(asset.name, kMaxNameLength) ||
            asset.name.empty() || (asset.source.empty() ? !hlod_proxy : !valid_relative_path(asset.source))) {
            set_error(error, "cooked manifest asset metadata is invalid");
            return false;
        }
        if (product_count > kMaxProductsPerAsset || source_dep_count > kMaxDependenciesPerAsset ||
            asset_dep_count > kMaxDependenciesPerAsset || product_count > reader.remaining() / 44 ||
            source_dep_count > reader.remaining() / 32 || asset_dep_count > reader.remaining() / 24) {
            set_error(error, "cooked manifest record count is implausible");
            return false;
        }

        asset.products.resize(product_count);
        std::set<std::pair<u32, u32>> product_keys;
        std::set<std::string> asset_product_paths;
        for (ProductInfo& product : asset.products) {
            u32 kind = 0;
            u32 codec = 0;
            u32 path_len = 0;
            [[maybe_unused]] u32 product_reserved = 0;
            if (!reader.read_u32(kind) || !reader.read_u32(product.sub) || !reader.read_u32(codec) ||
                !reader.read_u64(product.size) || !reader.read_hash(product.hash) ||
                !reader.read_u32(path_len) || !reader.read_u32(product_reserved) ||
                !reader.read_string(product.path)) {
                return false;
            }
            if (!valid_kind(kind) || product.path.size() != path_len || !valid_codec(codec) ||
                !valid_relative_path(product.path) || product.size == 0 || product.size > kMaxProductBytes) {
                set_error(error, "cooked manifest product is invalid");
                return false;
            }
            if (!product_keys.emplace(kind, product.sub).second) {
                set_error(error, "cooked manifest has a duplicate (kind, sub) product");
                return false;
            }
            if (!asset_product_paths.insert(product.path).second ||
                !product_paths.insert(product.path).second) {
                set_error(error, "cooked manifest has a duplicate product path");
                return false;
            }
            product.kind = static_cast<ProductKind>(kind);
            product.codec = static_cast<u8>(codec);
        }

        asset.source_dependencies.resize(source_dep_count);
        std::set<std::string> source_paths;
        for (SourceDependency& dependency : asset.source_dependencies) {
            u32 path_len = 0;
            [[maybe_unused]] u32 dependency_reserved = 0;
            if (!reader.read_u64(dependency.size) || !reader.read_hash(dependency.hash) ||
                !reader.read_u32(path_len) || !reader.read_u32(dependency_reserved) ||
                !reader.read_string(dependency.path)) {
                return false;
            }
            if (dependency.path.size() != path_len || !valid_relative_path(dependency.path) ||
                dependency.size > kMaxSourceBytes || !source_paths.insert(dependency.path).second) {
                set_error(error, "cooked manifest source dependency is invalid");
                return false;
            }
        }

        asset.dependencies.resize(asset_dep_count);
        std::set<std::tuple<u64, u64, u32, u32>> dependency_keys;
        for (AssetDependency& dependency : asset.dependencies) {
            u32 kind = 0;
            if (!reader.read_u64(dependency.id.hi) || !reader.read_u64(dependency.id.lo) ||
                !reader.read_u32(kind) || !reader.read_u32(dependency.sub)) {
                return false;
            }
            if (!valid_kind(kind)) {
                set_error(error, "cooked manifest dependency kind is invalid");
                return false;
            }
            if (!dependency_keys.emplace(dependency.id.hi, dependency.id.lo, kind, dependency.sub).second) {
                set_error(error, "cooked manifest has a duplicate dependency");
                return false;
            }
            dependency.kind = static_cast<ProductKind>(kind);
        }
    }

    if (!reader.ok() || reader.position() != payload.size()) {
        set_error(error, "cooked manifest payload has trailing data");
        return false;
    }

    std::vector<AssetId> ids;
    ids.reserve(manifest.assets.size());
    for (const ManifestAsset& asset : manifest.assets) {
        if (!asset.id.valid() || asset.name.empty() || asset.products.empty() ||
            asset.source_size > kMaxSourceBytes) {
            set_error(error, "cooked manifest asset is invalid");
            return false;
        }
        ids.push_back(asset.id);
    }
    std::sort(ids.begin(), ids.end());
    if (std::adjacent_find(ids.begin(), ids.end()) != ids.end()) {
        set_error(error, "cooked manifest contains a duplicate asset id");
        return false;
    }

    return true;
}

bool load_manifest(const std::filesystem::path& path, CookedManifest& manifest, std::string* error) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        set_error(error, "failed to open cooked manifest " + path.string());
        return false;
    }
    const std::streamoff size = file.tellg();
    if (size < 0) {
        set_error(error, "failed to size cooked manifest " + path.string());
        return false;
    }
    if (static_cast<u64>(size) > kMaxManifestBytes) {
        set_error(error, "cooked manifest exceeds the size budget " + path.string());
        return false;
    }
    file.seekg(0, std::ios::beg);
    std::vector<u8> bytes(static_cast<usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), size);
        if (!file) {
            set_error(error, "failed to read cooked manifest " + path.string());
            return false;
        }
    }
    return parse_manifest(bytes, manifest, error);
}

const ManifestAsset* find_asset(const CookedManifest& manifest, const AssetId& id) {
    const auto found = std::find_if(manifest.assets.begin(), manifest.assets.end(),
                                    [&](const ManifestAsset& asset) { return asset.id == id; });
    return found != manifest.assets.end() ? &*found : nullptr;
}

const ProductInfo* find_product(const ManifestAsset& asset, ProductKind kind, u32 sub) {
    const auto found =
        std::find_if(asset.products.begin(), asset.products.end(),
                     [&](const ProductInfo& product) { return product.kind == kind && product.sub == sub; });
    return found != asset.products.end() ? &*found : nullptr;
}

const ProductInfo* find_virtual_texture_product(const ManifestAsset& asset, bool astc_supported) {
    const ProductInfo* bc7 = find_product(asset, ProductKind::VirtualTexture, kVtexProductSubBc7);
    const ProductInfo* astc = find_product(asset, ProductKind::VirtualTexture, kVtexProductSubAstc4x4);
    if (astc_supported && astc != nullptr) {
        return astc;
    }
    // Keep an ASTC-only asset visible so the loader can report the codec
    // mismatch and try its own sibling fallback instead of silently ignoring it.
    return bc7 != nullptr ? bc7 : astc;
}

} // namespace whale::asset
