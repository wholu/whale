#pragma once

#include "whale/asset/AssetId.h"
#include "whale/asset/CookedFormat.h"
#include "whale/asset/Hash.h"

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace whale::asset {

// Runtime reader for cooked/manifest.whalebin. It is CPU-side and has no
// renderer, RHI, or platform dependency.
struct ProductInfo {
    ProductKind kind = ProductKind::Mesh;
    u32 sub = 0;
    u8 codec = 0; // 0 = none; zstd/lz4 are reserved for M16b packaging
    u64 size = 0;
    Hash128 hash;
    std::string path; // relative to the cooked root, forward slashes
};

struct SourceDependency {
    std::string path;
    u64 size = 0;
    Hash128 hash;
};

// A typed product edge, mirroring (AssetId, kind, sub).
struct AssetDependency {
    AssetId id;
    ProductKind kind = ProductKind::Mesh;
    u32 sub = 0;
};

struct ManifestAsset {
    AssetId id;
    std::string name;
    std::string source; // canonical path relative to the source root
    u64 source_size = 0;
    Hash128 source_hash;
    std::string importer;
    u32 importer_version = 0;
    u32 flags = 0;
    std::vector<ProductInfo> products;
    std::vector<SourceDependency> source_dependencies;
    std::vector<AssetDependency> dependencies;
};

struct CookedManifest {
    u16 major = 1;
    u16 minor = 0;
    std::string package;
    std::string platform;
    std::string profile;
    std::string cooker;                // cooker/importer toolchain identity, never a timestamp
    std::vector<ManifestAsset> assets; // dependency order, tie-broken by name
};

inline constexpr u16 kManifestMajor = 1;
inline constexpr u16 kManifestMinor = 0;

// ManifestAsset::flags bits for mesh products. Texture flags live in
// CookedTexture.h because they share the srgb/normal-map vocabulary.
inline constexpr u32 kManifestAssetFlagMeshlets = 1U << 0;
inline constexpr u32 kManifestAssetFlagHlod = 1U << 1;
inline constexpr u32 kManifestAssetFlagClusters = 1U << 2;
inline constexpr u32 kManifestAssetFlagVirtualTexture = 1U << 3;

// Virtual-texture products share ProductKind::VirtualTexture and are
// distinguished by `sub`: 0 is the BC7 fallback, 1 the ASTC 4x4 sibling.
// `codec` remains the generic payload codec (none/zstd), not a texture format.
inline constexpr u32 kVtexProductSubBc7 = 0;
inline constexpr u32 kVtexProductSubAstc4x4 = 1;

[[nodiscard]] std::vector<u8> encode_manifest(const CookedManifest& manifest, std::string* error = nullptr);
// Writes the container without the structural validation. Fixtures and fuzz
// seeds use it to exercise the parser with deliberately malformed manifests;
// production callers must use encode_manifest().
[[nodiscard]] std::vector<u8> encode_manifest_unchecked(const CookedManifest& manifest,
                                                        std::string* error = nullptr);
[[nodiscard]] bool parse_manifest(std::span<const u8> bytes, CookedManifest& manifest,
                                  std::string* error = nullptr);
[[nodiscard]] bool load_manifest(const std::filesystem::path& path, CookedManifest& manifest,
                                 std::string* error = nullptr);

[[nodiscard]] const ManifestAsset* find_asset(const CookedManifest& manifest, const AssetId& id);
[[nodiscard]] const ProductInfo* find_product(const ManifestAsset& asset, ProductKind kind, u32 sub);

// Selects the virtual-texture product the device should load. ASTC is chosen
// only when `astc_supported` is true and the ASTC sibling is present; the BC7
// product is the fallback. Returns null when the asset has no virtual texture.
[[nodiscard]] const ProductInfo* find_virtual_texture_product(const ManifestAsset& asset,
                                                              bool astc_supported);

} // namespace whale::asset
