#pragma once

#include "whale/asset/CookedMesh.h"
#include "whale/asset/CookedTexture.h"
#include "whale/asset/GlintCards.h"
#include "whale/asset/Hash.h"
#include "whale/asset/Image.h"
#include "whale/asset/Manifest.h"
#include "whale/cooker/LodCook.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace whale::cooker {

// Cooker toolchain version. Bump when the mesh/texture algorithm or container
// layout changes; it participates in the incremental cache key.
// 4: .kmesh v3 (Strata cluster pages and DAG).
// 5: optional .kvtex virtual texture product (P1).
// 6: sibling .kcards Glint surface-cache placement product (L2).
// 7: quantized geometry pages (v2 .kstrata).
// 8: optional per-vertex page skin stream for skinned sources. Static products
//    remain byte-identical; the bump only forces old skinned caches to recook.
inline constexpr u32 kCookerVersion = 8;
inline constexpr const char* kCookerVersionString = "p1-l2-3-skinned-pages";

struct CookOptions {
    std::filesystem::path manifest;
    std::filesystem::path output;
    bool force = false;
    bool meshlets = true;
    // Emit a sibling .kstrata product for meshes at or above this triangle
    // count. The plain .kmesh product is byte-identical with or without it.
    bool clusters = true;
    u32 strata_min_triangles = 64;
    // Emit a sibling .kcards product for every mesh. The .kmesh product is
    // byte-identical with or without it; card generation is deterministic.
    bool glint_cards = true;
    u32 max_vertices = 0; // 0 = unlimited (indices are always 32-bit)
    std::string texture_format = "auto";
    u32 texture_mips = 0; // 0 = full chain, 1 = no mips
    // Emit a sibling .kvtex virtual texture product for BC7 textures. The
    // fallback .ktex product is always emitted too.
    bool virtual_textures = false;
    // Emit a second `.astc.kvtex` sibling when the ASTC encoder is available.
    // The BC7 `.kvtex` product is always emitted, so the runtime can fall back
    // when the device does not support ASTC 4x4.
    bool vtex_astc = false;
    u32 vtex_page_size = 128;
    // Mesh LOD chain defaults; a manifest entry may override them per asset.
    LodChainOptions lods;
    bool verbose = false;
    std::string platform = "any";
    std::string profile = "default";
};

struct CookedAssetInfo {
    std::string name;
    bool skipped = false;
    std::string product_path;
    asset::Hash128 product_hash;
};

struct CookResult {
    bool ok = false;
    std::string error;
    u32 cooked_assets = 0;
    u32 skipped_assets = 0;
    asset::Hash128 manifest_hash;
    asset::Hash128 output_hash;
    std::vector<std::string> order; // dependency order, tie-broken by name
    std::vector<CookedAssetInfo> assets;
};

// Cooks every asset declared by the source manifest into output. Product files
// and manifest.whalebin are deterministic; .whalecook-state is the only file that
// carries previous-run decisions and is excluded from output_hash.
[[nodiscard]] CookResult cook(const CookOptions& options);

// Exposed for tests and future importers. Cooks one glTF mesh into memory and
// returns the canonical source file plus external dependency list.
struct MeshCookOptions {
    bool meshlets = true;
    bool clusters = true;
    u32 max_vertices = 0;
    LodChainOptions lods;
};

struct SourceFile {
    std::string path; // relative to the source root, forward slashes
    u64 size = 0;
    asset::Hash128 hash;
};

[[nodiscard]] bool cook_gltf_mesh(const std::filesystem::path& source,
                                  const std::filesystem::path& source_root, const MeshCookOptions& options,
                                  asset::CookedMesh& mesh, std::vector<SourceFile>& dependencies,
                                  std::string* error = nullptr);

// --- Texture cooking (M16b) -------------------------------------------------

enum class TextureFormatChoice {
    Auto,
    Rgba8,
    Bc7,
    Bc5,
    Astc4x4,
    Astc6x6,
};

enum class TextureAlphaChoice {
    Auto,
    Opaque,
    Straight,
    Premultiplied,
    Mask,
};

struct TextureCookOptions {
    bool srgb = true;
    bool normal_map = false;
    TextureAlphaChoice alpha = TextureAlphaChoice::Auto;
    u8 alpha_cutoff = 128;
    u32 mips = 0; // 0 = full chain, 1 = no mips, n = at most n levels
};

[[nodiscard]] const char* texture_format_choice_name(TextureFormatChoice choice);
[[nodiscard]] const char* texture_alpha_choice_name(TextureAlphaChoice choice);
[[nodiscard]] bool parse_texture_format_choice(std::string_view text, TextureFormatChoice& choice);
[[nodiscard]] bool parse_texture_alpha_choice(std::string_view text, TextureAlphaChoice& choice);

// True when the cooker was compiled with an ASTC encoder (WHALE_BUILD_ASTC=ON).
[[nodiscard]] bool astc_encoder_available();

// Resolves Auto to BC5 for normal maps, ASTC for mobile platforms, and BC7
// otherwise. Returns false with a message when the requested encoder is not
// available in this build.
[[nodiscard]] bool resolve_texture_format(TextureFormatChoice choice, bool normal_map,
                                          std::string_view platform, asset::TextureFormat& format,
                                          std::string* error = nullptr);

// Cooks one decoded image into the requested GPU format. The image is RGBA8.
[[nodiscard]] bool cook_texture_from_image(const asset::Image& image, asset::TextureFormat format,
                                           const TextureCookOptions& options, asset::CookedTexture& texture,
                                           std::string* error = nullptr);

// Cooks a PNG/JPEG source and records the source file hash for the manifest.
[[nodiscard]] bool cook_texture_source(const std::filesystem::path& source,
                                       const std::filesystem::path& source_root, asset::TextureFormat format,
                                       const TextureCookOptions& options, asset::CookedTexture& texture,
                                       std::vector<SourceFile>& dependencies, std::string* error = nullptr);

} // namespace whale::cooker
