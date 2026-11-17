#pragma once

#include "whale/asset/Manifest.h"
#include "whale/asset/Pak.h"
#include "whale/asset/PatchManifest.h"

#include <filesystem>
#include <string>
#include <vector>

namespace whale::asset {

struct PatchBuildOptions {
    i32 zstd_level = 3;
    bool compress = false;
    bool allow_delta = true;
    u32 alignment = kPakDefaultAlignment;
};

struct PatchBuildConfig {
    // Base pak followed by every patch pak already applied, in order.
    std::vector<std::filesystem::path> base_layers;
    // One manifest per patch layer (base_layers.size() - 1 of them), in order.
    std::vector<std::filesystem::path> parent_patch_manifests;
    // Cooked output directory for the new version. `manifest.whalebin` is
    // packed as well so the patch can publish a new manifest.
    std::filesystem::path new_content;
    std::filesystem::path new_manifest; // empty => new_content/manifest.whalebin
    // Extra paths to remove even when the new manifest is absent.
    std::vector<std::string> removals;
    std::string package;
    std::string platform;
    PatchBuildOptions options;
};

struct PatchBuildResult {
    bool ok = false;
    std::string error;
    std::vector<u8> pak_bytes;
    std::vector<u8> manifest_bytes;
    PatchManifest manifest;
    u32 unchanged_products = 0;
    u32 added_products = 0;
    u32 updated_products = 0;
    u32 delta_products = 0;
    u32 removed_products = 0;
    u64 changed_raw_bytes = 0;
};

// Builds a patch pak containing only changed/added entries plus removals.
// Unchanged products stay in the base layers, so no full recook or full
// re-download is needed. Changed entries are stored as WHALED deltas when that is
// smaller than a complete blob. The returned manifest is validated as the next
// link of the supplied parent chain.
[[nodiscard]] PatchBuildResult build_patch(const PatchBuildConfig& config);

// Writes the pak and manifest atomically (temporary file then rename).
[[nodiscard]] bool write_patch(const std::filesystem::path& pak_path,
                               const std::filesystem::path& manifest_path, const PatchBuildResult& result,
                               std::string* error = nullptr);

} // namespace whale::asset
