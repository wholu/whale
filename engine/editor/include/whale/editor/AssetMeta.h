#pragma once

#include "whale/asset/AssetId.h"
#include "whale/core/FormatMagic.h"
#include "whale/asset/Hash.h"
#include "whale/core/Config.h"
#include "whale/editor/ImportSettings.h"

#include <atomic>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace whale::editor {

// Version of the .whalemeta sidecar written by this editor. The major number is
// the only compatibility gate: a newer sidecar is rejected instead of being
// partially interpreted, so a downgraded editor cannot silently lose options.
inline constexpr u16 kAssetMetaVersion = 1;
inline constexpr std::string_view kAssetMetaMagic = format::kAssetMeta;

// One staged output of an import. The hash and size are recorded at stage time
// so reimport detection can tell a changed product from a missing one without
// trusting file timestamps.
struct AssetProduct {
    std::string path; // project-relative, forward slashes
    asset::Hash128 hash;
    u64 size = 0;

    [[nodiscard]] bool operator==(const AssetProduct&) const = default;
};

// How a source file is reimported. Paths are project-relative with forward
// slashes so a sidecar committed on Windows still resolves on other hosts.
struct AssetMeta {
    u16 version = kAssetMetaVersion;
    std::string name;
    asset::AssetId id;
    std::string source_path;  // original source, project-relative when possible
    std::string staged_path;  // staged copy, project-relative
    asset::Hash128 content_hash;
    u64 source_size = 0;
    std::string importer; // "texture", "mesh", or "material"
    u32 importer_version = 1;
    asset::Hash128 options_hash;
    ImportOptions options;
    CookState cook_state = CookState::NotCooked;
    u32 reimport_count = 0;
    // Dependency graph inputs. Older sidecars omit both lists; the database then
    // treats `staged_path` as the single implicit product. `references` are
    // project-relative paths this asset consumes, not files it produces.
    std::vector<AssetProduct> products;
    std::vector<std::string> references;
};



// transaction/undo object for .whalemeta sidecars, so staging into a local
// AssetMeta and committing once on success is the analogue. The larger
// AssetDatabase record-retention behavior is out of scope (excluded file).
//
// Process-wide opt-in switch, default OFF. With the gate off, load/parse keep
// their legacy in-place behavior byte-for-byte, including partial fields left
// behind by a rejected parse. With the gate on, any rejection leaves the
// caller's AssetMeta bit-identical and only a fully parsed document replaces it.
// No wire/save/sidecar-format change is made by this feature.
namespace asset_meta_transaction_detail {
inline std::atomic<bool>& gate() noexcept {
    static std::atomic<bool> value{false};
    return value;
}
inline std::atomic<u64>& preserved_rejections_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& committed_loads_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& file_rejections_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
} // namespace asset_meta_transaction_detail

inline void set_asset_meta_transactional_enabled(bool enabled) noexcept {
    asset_meta_transaction_detail::gate().store(enabled, std::memory_order_relaxed);
}
[[nodiscard]] inline bool asset_meta_transactional_enabled() noexcept {
    return asset_meta_transaction_detail::gate().load(std::memory_order_relaxed);
}

struct AssetMetaTransactionalStats {
    u64 preserved_rejections = 0; // gated parse rejections that preserved the caller's object
    u64 committed_loads = 0;      // gated parse/load successes committed in one assignment
    u64 file_rejections = 0;      // gated load rejections from a missing or unreadable file
};

[[nodiscard]] inline AssetMetaTransactionalStats asset_meta_transactional_stats() noexcept {
    return AssetMetaTransactionalStats{
        asset_meta_transaction_detail::preserved_rejections_counter().load(std::memory_order_relaxed),
        asset_meta_transaction_detail::committed_loads_counter().load(std::memory_order_relaxed),
        asset_meta_transaction_detail::file_rejections_counter().load(std::memory_order_relaxed)};
}
// Individual accessors for callers that only need one counter.
[[nodiscard]] inline u64 preserved_rejections() noexcept {
    return asset_meta_transaction_detail::preserved_rejections_counter().load(
        std::memory_order_relaxed);
}
[[nodiscard]] inline u64 committed_loads() noexcept {
    return asset_meta_transaction_detail::committed_loads_counter().load(std::memory_order_relaxed);
}
[[nodiscard]] inline u64 file_rejections() noexcept {
    return asset_meta_transaction_detail::file_rejections_counter().load(std::memory_order_relaxed);
}
inline void reset_asset_meta_transactional_stats() noexcept {
    asset_meta_transaction_detail::preserved_rejections_counter().store(0, std::memory_order_relaxed);
    asset_meta_transaction_detail::committed_loads_counter().store(0, std::memory_order_relaxed);
    asset_meta_transaction_detail::file_rejections_counter().store(0, std::memory_order_relaxed);
}

// Reads a whole file, returning its content hash and size. Used by both the
// import pipeline and the thumbnail cache, so UI hashes and sidecar hashes agree.
[[nodiscard]] bool hash_source_file(const std::filesystem::path& path, asset::Hash128& hash,
                                    u64& size, std::string* error = nullptr);

[[nodiscard]] std::string serialize_asset_meta(const AssetMeta& meta);
[[nodiscard]] bool parse_asset_meta(std::string_view text, AssetMeta& meta,
                                    std::string* error = nullptr);
[[nodiscard]] bool load_asset_meta(const std::filesystem::path& path, AssetMeta& meta,
                                   std::string* error = nullptr);
[[nodiscard]] bool save_asset_meta(const std::filesystem::path& path, const AssetMeta& meta,
                                   std::string* error = nullptr);

// The sidecar sits next to the staged source: cube.gltf -> cube.gltf.whalemeta.
[[nodiscard]] std::filesystem::path asset_meta_path(const std::filesystem::path& staged_path);

} // namespace whale::editor
