#pragma once

#include "whale/core/Config.h"
#include "whale/scene/Entity.h"
#include "whale/scene/SceneSerialization.h"

#include <atomic>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace whale {
class Scene;
}

namespace whale::editor {

enum class AssetRefStatus : u32 {
    Unresolved = 0,
    Resolved = 1,
    Ignored = 2,
};

// Editor-side asset reference carried by an entity and serialized into the
// .whalescene document. It is deliberately not a scene component: the scene layer
// stays editor-free, and the codec below rides the existing external-component
// path with the editor material.
struct EditorAssetRefComponent {
    u32 kind = 0; // AssetKind value
    u32 status = static_cast<u32>(AssetRefStatus::Unresolved);
    std::string source_path;   // original path, project-relative when possible
    std::string resolved_path; // Locate/Replace result; empty until resolved
};

struct MissingReference {
    Entity entity = kInvalidEntity;
    std::string source_path;
    std::string resolved_path;
};

enum class AssetRecoveryAction {
    Locate,
    Replace,
    Ignore,
};

[[nodiscard]] std::vector<u8> encode_asset_reference(const EditorAssetRefComponent& reference);
[[nodiscard]] bool decode_asset_reference(std::span<const u8> bytes,
                                          EditorAssetRefComponent& reference);

// Name/version match the JSON component record. The codec captures the scene so
// load can emplace the component on the entity that was just created.
[[nodiscard]] SceneComponentCodec make_editor_asset_ref_codec(Scene& scene);

// Attach/update the reference component. `source` is stored project-relative if
// it lives under `root`, otherwise as an absolute generic path.
void attach_asset_reference(Scene& scene, Entity entity, const std::filesystem::path& source,
                            const std::filesystem::path& root, u32 kind);

// References whose file is absent and whose status is not Ignored.
[[nodiscard]] std::vector<MissingReference> scan_missing_references(
    Scene& scene, const std::filesystem::path& root);

// Records the decision in the entity component, which the scene document then
// persists. Locate/Replace require an existing file.
[[nodiscard]] bool apply_asset_recovery(Scene& scene, Entity entity, AssetRecoveryAction action,
                                        const std::filesystem::path& chosen,
                                        const std::filesystem::path& root,
                                        std::string* error = nullptr);

[[nodiscard]] std::string make_project_relative(const std::filesystem::path& root,
                                                const std::filesystem::path& file);
[[nodiscard]] std::filesystem::path asset_reference_path(const EditorAssetRefComponent& reference);

// ---------------------------------------------------------------------------
// Rename-safe document exports.
//
// the reference keeps .uasset exports valid by listening to the workspace outliner's
// asset-rename delegate. Whale has no reachable equivalent here: EditorAppImpl.h

// spawn -> save -> scan -> recover chain in AssetRecovery plus an exposed
// helper for a future host hook; the the reference rename-delegate sub-rule is DROPPED,
// not faked. The switch is process-wide, default OFF: with it off every path,
// status, codec byte and counter below is unchanged.
// ---------------------------------------------------------------------------

namespace asset_reference_remap_detail {
inline std::atomic<bool>& gate() noexcept {
    static std::atomic<bool> value{false};
    return value;
}
inline std::atomic<u64>& remaps_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& no_ops_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& stale_skips_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
inline std::atomic<u64>& applied_renames_counter() noexcept {
    static std::atomic<u64> value{0};
    return value;
}
} // namespace asset_reference_remap_detail

inline void set_asset_reference_remap_enabled(bool enabled) noexcept {
    asset_reference_remap_detail::gate().store(enabled, std::memory_order_relaxed);
}
[[nodiscard]] inline bool asset_reference_remap_enabled() noexcept {
    return asset_reference_remap_detail::gate().load(std::memory_order_relaxed);
}

struct AssetReferenceRemapStats {
    u64 remaps = 0;           // strings rewritten by a gated remap request
    u64 no_ops = 0;           // gated remap requests that matched nothing
    u64 stale_skips = 0;      // resolved exports skipped on load: path no longer resolves
    u64 applied_renames = 0;  // Locate decisions that actually rewrote a reference
};

[[nodiscard]] inline AssetReferenceRemapStats asset_reference_remap_stats() noexcept {
    return AssetReferenceRemapStats{
        asset_reference_remap_detail::remaps_counter().load(std::memory_order_relaxed),
        asset_reference_remap_detail::no_ops_counter().load(std::memory_order_relaxed),
        asset_reference_remap_detail::stale_skips_counter().load(std::memory_order_relaxed),
        asset_reference_remap_detail::applied_renames_counter().load(std::memory_order_relaxed)};
}
[[nodiscard]] inline u64 asset_reference_remaps() noexcept {
    return asset_reference_remap_detail::remaps_counter().load(std::memory_order_relaxed);
}
[[nodiscard]] inline u64 asset_reference_no_ops() noexcept {
    return asset_reference_remap_detail::no_ops_counter().load(std::memory_order_relaxed);
}
[[nodiscard]] inline u64 asset_reference_stale_skips() noexcept {
    return asset_reference_remap_detail::stale_skips_counter().load(std::memory_order_relaxed);
}
[[nodiscard]] inline u64 asset_reference_applied_renames() noexcept {
    return asset_reference_remap_detail::applied_renames_counter().load(std::memory_order_relaxed);
}
inline void reset_asset_reference_remap_stats() noexcept {
    asset_reference_remap_detail::remaps_counter().store(0, std::memory_order_relaxed);
    asset_reference_remap_detail::no_ops_counter().store(0, std::memory_order_relaxed);
    asset_reference_remap_detail::stale_skips_counter().store(0, std::memory_order_relaxed);
    asset_reference_remap_detail::applied_renames_counter().store(0, std::memory_order_relaxed);
}

// Pure: rewrites only whole-segment, project-relative prefix matches in the two
// strings, preserving every remaining segment. Separators are normalized to
// '/'; comparison is case-insensitive on Windows and case-sensitive on POSIX.
// Ignored/foreign paths have no status here, so callers gate on status before
// invoking it. `changed` is set when either string was rewritten. The bool
// return false means the old/new pair itself was unusable (empty, absolute or
// containing '..'); a foreign but valid rename returns true with `changed=false`.
[[nodiscard]] bool remap_asset_reference(std::string& source_path, std::string& resolved_path,
                                         std::string_view old_path, std::string_view new_path,
                                         bool& changed);

// Status-aware, gate-checked host hook. Counts a remap or a no-op when the gate
// is on; leaves an Ignored component and both strings untouched.
[[nodiscard]] bool apply_asset_reference_remap(EditorAssetRefComponent& reference,
                                               std::string_view old_path,
                                               std::string_view new_path, bool& changed);

// Project root used to resolve stored paths on codec load. Set by the recovery
// chain (attach/scan/apply and the dialog); reading it does not change behavior.
void set_asset_reference_root(const std::filesystem::path& root);
[[nodiscard]] std::filesystem::path asset_reference_root();

} // namespace whale::editor
