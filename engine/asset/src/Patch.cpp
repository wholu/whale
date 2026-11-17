#include "whale/asset/Patch.h"

#include "whale/core/AtomicFile.h"
#include "whale/asset/LayeredPak.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <set>

namespace whale::asset {
namespace {

void set_error(std::string* error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
}

[[nodiscard]] bool read_file(const std::filesystem::path& path, std::vector<u8>& bytes,
                             std::string* error) {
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
    file.seekg(0, std::ios::beg);
    bytes.resize(static_cast<usize>(size));
    if (!bytes.empty()) {
        file.read(reinterpret_cast<char*>(bytes.data()), size);
        if (!file) {
            set_error(error, "failed to read " + path.string());
            return false;
        }
    }
    return true;
}

struct ProductRef {
    AssetId id;
    ProductKind kind = ProductKind::Mesh;
    u32 sub = 0;
    u64 size = 0;
    Hash128 hash;
};

using ProductMap = std::map<std::string, ProductRef>;

struct LoadedManifest {
    CookedManifest manifest;
    ProductMap products;
};

[[nodiscard]] bool collect_products(const CookedManifest& manifest, ProductMap& products,
                                    std::string* error) {
    products.clear();
    for (const ManifestAsset& asset : manifest.assets) {
        for (const ProductInfo& product : asset.products) {
            const std::string path = normalize_pak_path(product.path);
            if (path.empty()) {
                set_error(error, "manifest product path is invalid: " + product.path);
                return false;
            }
            ProductRef reference;
            reference.id = asset.id;
            reference.kind = product.kind;
            reference.sub = product.sub;
            reference.size = product.size;
            reference.hash = product.hash;
            if (!products.emplace(path, reference).second) {
                set_error(error, "manifest contains a duplicate product path: " + path);
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] bool load_manifest_products(const std::filesystem::path& path, LoadedManifest& loaded,
                                          std::string* error) {
    if (!load_manifest(path, loaded.manifest, error)) {
        return false;
    }
    return collect_products(loaded.manifest, loaded.products, error);
}

[[nodiscard]] bool parse_manifest_products(std::span<const u8> bytes, LoadedManifest& loaded,
                                           std::string* error) {
    if (!parse_manifest(bytes, loaded.manifest, error)) {
        return false;
    }
    return collect_products(loaded.manifest, loaded.products, error);
}

} // namespace

PatchBuildResult build_patch(const PatchBuildConfig& config) {
    PatchBuildResult result;
    if (config.base_layers.empty()) {
        set_error(&result.error, "a patch requires at least a base pak layer");
        return result;
    }
    if (config.base_layers.size() != config.parent_patch_manifests.size() + 1) {
        set_error(&result.error, "each patch layer needs its parent manifest");
        return result;
    }
    std::error_code code;
    if (!std::filesystem::is_directory(config.new_content, code)) {
        set_error(&result.error, config.new_content.string() + " is not a directory");
        return result;
    }

    std::vector<PatchManifest> chain;
    chain.reserve(config.parent_patch_manifests.size());
    for (const std::filesystem::path& path : config.parent_patch_manifests) {
        std::vector<u8> bytes;
        if (!read_file(path, bytes, &result.error)) {
            return result;
        }
        PatchManifest manifest;
        if (!parse_patch_manifest(bytes, manifest, &result.error)) {
            return result;
        }
        chain.push_back(std::move(manifest));
    }

    LayeredPak previous;
    for (usize layer = 0; layer < config.base_layers.size(); ++layer) {
        std::vector<std::string> removals;
        if (layer > 0) {
            for (const PatchRemoval& removal : chain[layer - 1].removals) {
                removals.push_back(removal.path);
            }
        }
        if (!previous.add_layer(config.base_layers[layer], removals, &result.error)) {
            return result;
        }
    }
    const u64 base_build_id = previous.layer_build_id(0);
    if (!validate_patch_chain(chain, base_build_id, &result.error)) {
        return result;
    }
    for (usize index = 0; index < chain.size(); ++index) {
        if (previous.layer_build_id(index + 1) != chain[index].pak_build_id) {
            set_error(&result.error, "base layer does not match its parent patch manifest");
            return result;
        }
    }

    LoadedManifest next_manifest;
    const std::filesystem::path manifest_path = config.new_manifest.empty()
                                                    ? config.new_content / "manifest.whalebin"
                                                    : config.new_manifest;
    const bool has_next_manifest = std::filesystem::is_regular_file(manifest_path, code);
    if (has_next_manifest && !load_manifest_products(manifest_path, next_manifest, &result.error)) {
        return result;
    }

    std::map<std::string, std::vector<u8>> files;
    std::filesystem::recursive_directory_iterator iterator(
        config.new_content, std::filesystem::directory_options::skip_permission_denied, code);
    if (code) {
        set_error(&result.error,
                  "failed to scan " + config.new_content.string() + ": " + code.message());
        return result;
    }
    for (const std::filesystem::directory_entry& entry : iterator) {
        if (!entry.is_regular_file(code)) {
            continue;
        }
        if (entry.path().filename() == ".whalecook-state" ||
            whale::core::is_atomic_temp(entry.path()) ||
            entry.path().filename() == "manifest.whalebin") {
            continue;
        }
        const std::filesystem::path relative = std::filesystem::relative(entry.path(), config.new_content, code);
        if (code) {
            set_error(&result.error, "failed to relativize " + entry.path().string());
            return result;
        }
        const std::string path = normalize_pak_path(relative.generic_string());
        if (path.empty()) {
            set_error(&result.error, "invalid packed path for " + entry.path().string());
            return result;
        }
        std::vector<u8> bytes;
        if (!read_file(entry.path(), bytes, &result.error)) {
            return result;
        }
        if (!files.emplace(path, std::move(bytes)).second) {
            set_error(&result.error, "duplicate packed path " + path);
            return result;
        }
    }
    if (has_next_manifest) {
        std::vector<u8> bytes;
        if (!read_file(manifest_path, bytes, &result.error)) {
            return result;
        }
        files["manifest.whalebin"] = std::move(bytes);
    }

    // A delta cook may emit only changed products. Every manifest product must
    // either be present or already match the previous layer byte-for-byte.
    for (const auto& [path, product] : next_manifest.products) {
        if (files.contains(path)) {
            continue;
        }
        const PakEntry* old = previous.find(path);
        if (old == nullptr || old->hash != product.hash || old->raw_size != product.size ||
            old->id != product.id || old->kind != product.kind || old->sub != product.sub) {
            set_error(&result.error, "changed manifest product is missing from the patch input: " + path);
            return result;
        }
    }

    LoadedManifest old_manifest;
    bool has_old_manifest = false;
    if (const PakEntry* entry = previous.find("manifest.whalebin"); entry != nullptr) {
        std::vector<u8> bytes;
        if (!previous.read("manifest.whalebin", bytes, &result.error)) {
            return result;
        }
        if (!parse_manifest_products(bytes, old_manifest, &result.error)) {
            return result;
        }
        has_old_manifest = true;
    }

    std::set<std::string> removal_paths;
    if (has_old_manifest) {
        for (const auto& [path, product] : old_manifest.products) {
            static_cast<void>(product);
            if (!next_manifest.products.contains(path)) {
                removal_paths.insert(path);
            }
        }
    } else {
        for (const std::string& path : previous.paths()) {
            if (path != "manifest.whalebin" && !files.contains(path)) {
                removal_paths.insert(path);
            }
        }
    }
    for (const std::string& removal : config.removals) {
        const std::string path = normalize_pak_path(removal);
        if (path.empty()) {
            set_error(&result.error, "invalid removal path \"" + removal + "\"");
            return result;
        }
        if (files.contains(path)) {
            set_error(&result.error, "cannot both update and remove \"" + path + "\"");
            return result;
        }
        if (previous.find(path) == nullptr) {
            set_error(&result.error, "removal path is not present in the previous layers: " + path);
            return result;
        }
        removal_paths.insert(path);
    }
    for (const std::string& path : removal_paths) {
        if (files.contains(path)) {
            set_error(&result.error, "removal path is still present in the patch input: " + path);
            return result;
        }
    }

    std::vector<PakBuildEntry> entries;
    for (auto& [path, bytes] : files) {
        const auto product = next_manifest.products.find(path);
        PakBuildEntry entry;
        entry.path = path;
        if (product != next_manifest.products.end()) {
            entry.id = product->second.id;
            entry.kind = product->second.kind;
            entry.sub = product->second.sub;
        } else {
            entry.id = make_asset_id(path);
        }
        entry.compress = config.options.compress;
        entry.align = config.options.alignment;

        const PakEntry* old = previous.find(path);
        if (old != nullptr && old->id == entry.id && old->kind == entry.kind && old->sub == entry.sub &&
            old->raw_size == bytes.size() && old->hash == hash128(bytes)) {
            ++result.unchanged_products;
            continue;
        }
        entry.bytes = bytes;
        result.changed_raw_bytes += bytes.size();
        if (old != nullptr) {
            ++result.updated_products;
            if (config.options.allow_delta) {
                std::vector<u8> old_bytes;
                if (!previous.read(path, old_bytes, &result.error)) {
                    return result;
                }
                if (!old_bytes.empty()) {
                    entry.delta_base = std::move(old_bytes);
                }
            }
        } else {
            ++result.added_products;
        }
        entries.push_back(std::move(entry));
    }
    if (entries.empty() && removal_paths.empty()) {
        set_error(&result.error, "patch contains no changes");
        return result;
    }

    PakBuildOptions build_options;
    build_options.alignment = config.options.alignment;
    build_options.zstd_level = config.options.zstd_level;
    const PakBuildResult pak = build_pak(entries, build_options, &result.error);
    if (pak.bytes.size() < kPakHeaderSize) {
        return result;
    }
    result.pak_bytes = pak.bytes;

    PakOpenOptions options;
    options.strict_string_table = true;
    PakReader reader;
    if (!reader.open(pak.bytes, options, &result.error)) {
        return result;
    }
    for (const PakEntry& entry : reader.entries()) {
        PatchChange change;
        change.path = entry.path;
        change.id = entry.id;
        change.kind = entry.kind;
        change.sub = entry.sub;
        change.delta = entry.codec == PakCodec::ZstdDelta;
        change.raw_size = entry.raw_size;
        change.product_hash = entry.hash;
        if (change.delta) {
            ++result.delta_products;
        }
        result.manifest.changes.push_back(std::move(change));
    }
    for (const std::string& path : removal_paths) {
        const PakEntry* entry = previous.find(path);
        if (entry == nullptr) {
            set_error(&result.error, "removal path is not present in the previous layers: " + path);
            return result;
        }
        PatchRemoval removal;
        removal.path = path;
        removal.id = entry->id;
        removal.kind = entry->kind;
        removal.sub = entry->sub;
        result.manifest.removals.push_back(std::move(removal));
        ++result.removed_products;
    }

    result.manifest.sequence = chain.size() + 1;
    result.manifest.base_build_id = previous.layer_build_id(config.base_layers.size() - 1);
    result.manifest.pak_build_id = pak.build_id;
    result.manifest.pak_digest = pak.digest;
    result.manifest.parent_chain_hash = chain.empty() ? Hash128{} : chain.back().chain_hash;
    result.manifest.package = config.package.empty() ? next_manifest.manifest.package : config.package;
    result.manifest.platform = config.platform.empty() ? next_manifest.manifest.platform : config.platform;
    if (result.manifest.package.empty() && !chain.empty()) {
        result.manifest.package = chain.back().package;
    }
    if (result.manifest.platform.empty() && !chain.empty()) {
        result.manifest.platform = chain.back().platform;
    }
    result.manifest_bytes = encode_patch_manifest(result.manifest, &result.error);
    if (result.manifest_bytes.size() < kPatchHeaderSize) {
        return result;
    }

    chain.push_back(result.manifest);
    if (!validate_patch_chain(chain, base_build_id, &result.error)) {
        return result;
    }
    result.ok = true;
    return result;
}

bool write_patch(const std::filesystem::path& pak_path, const std::filesystem::path& manifest_path,
                 const PatchBuildResult& result, std::string* error) {
    if (!result.ok || result.pak_bytes.size() < kPakHeaderSize ||
        result.manifest_bytes.size() < kPatchHeaderSize) {
        set_error(error, "patch result is incomplete");
        return false;
    }
    // The manifest names the pak build id and digest, so it is the commit
    // point: publish the pak first. If the pak write fails, callers keep the
    // previous manifest instead of one that points at a stale or missing pak.
    if (!whale::core::write_file_atomic(pak_path, result.pak_bytes, error)) {
        return false;
    }
    return whale::core::write_file_atomic(manifest_path, result.manifest_bytes, error);
}

} // namespace whale::asset
