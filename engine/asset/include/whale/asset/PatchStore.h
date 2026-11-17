#pragma once

#include "whale/asset/LayeredPak.h"
#include "whale/asset/PatchManifest.h"

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whale::asset {

struct PatchLayerRef {
    std::filesystem::path pak;            // relative to the version directory
    std::filesystem::path patch_manifest; // empty for the base layer
};

struct PatchVersion {
    std::string id;
    std::vector<PatchLayerRef> layers; // base first, then patches in order
};

inline constexpr const char* kPatchStateFile = "active.whalestate";
inline constexpr const char* kPatchVersionFile = "version.whalelist";
inline constexpr const char* kPatchVersionsDir = "versions";
inline constexpr const char* kPatchStateDir = "state";

// Validates and encodes a version descriptor. The text format is:
//
//   WHALELAYERS\t1
//   version\t<id>
//   layer\t<pak>\t-
//   layer\t<pak>\t<patch-manifest>
//
// Paths are relative to the version directory and may not escape it.
[[nodiscard]] bool valid_patch_version_id(std::string_view id);
[[nodiscard]] std::vector<u8> encode_patch_version(const PatchVersion& version,
                                                   std::string* error = nullptr);
[[nodiscard]] bool parse_patch_version(std::span<const u8> bytes, PatchVersion& version,
                                       std::string* error = nullptr);

// Versioned install directory with an atomically switched active pointer.
//
//   <root>/versions/<id>/version.whalelist  descriptor
//   <root>/versions/<id>/*.whalepak         base and patch paks
//   <root>/state/active.whalestate           active + previous version
//
// activate() validates the whole chain before replacing the state file in one
// atomic rename, so a failed patch leaves the previous version active.
// rollback() atomically swaps active and previous. Old versions are never
// deleted, so a reader that still holds the previous LayeredPak keeps working.
class PatchStore {
public:
    explicit PatchStore(std::filesystem::path root);

    [[nodiscard]] const std::filesystem::path& root() const noexcept { return root_; }

    // Writes/validates <root>/versions/<id>/version.whalelist without switching.
    [[nodiscard]] bool add_version(const PatchVersion& version, std::string* error = nullptr);

    // Validates and atomically makes `id` the active version. `previous`
    // becomes the formerly active version.
    [[nodiscard]] bool activate(std::string_view id, std::string* error = nullptr);

    // add_version() followed by activate().
    [[nodiscard]] bool install(const PatchVersion& version, std::string* error = nullptr);

    // Atomically swaps back to the previous version.
    [[nodiscard]] bool rollback(std::string* error = nullptr);

    [[nodiscard]] std::string active_version() const;
    [[nodiscard]] std::string previous_version() const;

    [[nodiscard]] bool read_version(std::string_view id, PatchVersion& version,
                                    std::string* error = nullptr) const;
    [[nodiscard]] bool open_version(std::string_view id, LayeredPak& layered,
                                    std::string* error = nullptr) const;
    [[nodiscard]] bool open_active(LayeredPak& layered, std::string* error = nullptr) const;

    // Validates the version descriptor, all pak files, and the manifest chain.
    [[nodiscard]] bool validate_version(const PatchVersion& version,
                                        std::string* error = nullptr) const;

private:
    [[nodiscard]] std::filesystem::path version_directory(std::string_view id) const;
    [[nodiscard]] bool read_state(std::string& active, std::string& previous,
                                  std::string* error = nullptr) const;
    [[nodiscard]] bool write_state(std::string_view active, std::string_view previous,
                                   std::string* error = nullptr) const;

    std::filesystem::path root_;
};

} // namespace whale::asset
