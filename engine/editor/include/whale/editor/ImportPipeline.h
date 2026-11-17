#pragma once

#include "whale/asset/Hash.h"
#include "whale/core/Config.h"
#include "whale/editor/AssetMeta.h"
#include "whale/editor/ImportSettings.h"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace whale::editor {

// Bumped whenever the staged bytes or default interpretation change. Reimport
// compares it with the sidecar so a tool update invalidates old imports.
inline constexpr u32 kAssetImporterVersion = 1;

struct SourcePreview {
    ImportKind kind = ImportKind::Unknown;
    bool valid = false;
    u32 width = 0;
    u32 height = 0;
    u64 vertex_count = 0;
    u64 index_count = 0;
    u32 triangle_count = 0;
    u32 submesh_count = 0;
    std::string message;
};

struct ImportRequest {
    std::filesystem::path source;
 // Relative to the project asset root, or an absolute path inside it.
 // Empty means "imported".
    std::filesystem::path destination = "imported";
 // Empty derives the name from the source stem.
    std::string name;
    ImportOptions options;
    ConflictPolicy conflict = ConflictPolicy::KeepBoth;
};

struct ImportResult {
    bool ok = false;
    bool reimported = false;
    std::filesystem::path staged_path;
    std::filesystem::path meta_path;
    AssetMeta meta;
    std::string error;
    std::vector<std::string> warnings;
};

// Copies a source into the project, writes cube.gltf.whalemeta, and fires the cook
// hook. It is deliberately UI-free: the modal, OS drop, and tests all drive the
// same code path.
class ImportPipeline {
public:
    void set_root(std::filesystem::path root);
    [[nodiscard]] const std::filesystem::path& root() const { return root_; }

 // Cook trigger. The editor appends to a queue file; tests capture the calls.
 // When no hook is set, set_cook_queue() provides a default file sink.
    void set_cook_hook(std::function<void(const ImportResult&)> hook);
    void set_cook_queue(std::filesystem::path queue_path);

    [[nodiscard]] SourcePreview preview_source(const std::filesystem::path& source,
                                               std::string* error = nullptr) const;

    [[nodiscard]] bool import_file(const ImportRequest& request, ImportResult& result,
                                   std::string* error = nullptr);
 // Re-stages a previously imported file. Returns false only on failure; a
 // result with reimported=false means the source and options were unchanged.
    [[nodiscard]] bool reimport_meta(const std::filesystem::path& meta_path, ImportResult& result,
                                     std::string* error = nullptr);
 // Applies new settings from the import modal, then re-stages if the source
 // or the option hash differs from the sidecar.
    [[nodiscard]] bool reimport_meta(const std::filesystem::path& meta_path,
                                     const ImportOptions& options, ImportResult& result,
                                     std::string* error = nullptr);
 // Scans destination directories for *.whalemeta and reimports changed ones.
    u32 reimport_changed(std::vector<ImportResult>* results = nullptr,
                         std::string* error = nullptr);

    [[nodiscard]] static bool needs_reimport(const AssetMeta& meta,
                                             const std::filesystem::path& source,
                                             const ImportOptions& options);
    [[nodiscard]] static asset::Hash128 options_hash(const ImportOptions& options);

 // Path policy. canonicalize() resolves symlinks/.. that already exist;
 // is_within() rejects a candidate that escapes the asset root. Both are
 // public so the UI can validate before calling import_file().
    [[nodiscard]] static std::filesystem::path canonicalize(const std::filesystem::path& path);
    [[nodiscard]] static bool is_within(const std::filesystem::path& root,
                                        const std::filesystem::path& candidate);
    [[nodiscard]] static std::filesystem::path relative_to(const std::filesystem::path& root,
                                                          const std::filesystem::path& file);
    [[nodiscard]] static bool validate_destination(const std::filesystem::path& root,
                                                   const std::filesystem::path& destination,
                                                   std::filesystem::path& canonical,
                                                   std::string* error = nullptr);
    [[nodiscard]] static bool validate_asset_name(std::string_view name,
                                                  std::string* error = nullptr);
    [[nodiscard]] static std::string sanitize_asset_name(std::string_view name,
                                                         std::string* error = nullptr);

 // (give imported assets a name


 // narrow identifier-like policy (leading letter/underscore, then alphanumeric
 // or underscore) is applied ONLY at this import choke for names derived from
 // a source filename. No importer subsystem is faked, and an explicit
 // ImportRequest::name stays caller-authoritative (the reference's DestinationName rule).
 // Process-wide opt-in gate, default OFF: with it off every path below is
 // byte-identical to the legacy importer; no wire/save/sidecar/ABI change.
    static void set_asset_name_allowed_enabled(bool enabled) noexcept;
    [[nodiscard]] static bool asset_name_allowed_enabled() noexcept;

    struct AssetNameAllowedStats {
        u64 names_checked = 0;         // derived names evaluated while the gate is on
        u64 names_fixed = 0;           // derived names rewritten into the allowed form
        u64 explicit_skips = 0;        // caller-supplied names passed through verbatim
        u64 prediction_matches = 0;    // reimport prediction agreed with the sidecar stem
        u64 prediction_mismatches = 0; // additive diagnostic; the sidecar path is never rewritten
    };
    [[nodiscard]] static AssetNameAllowedStats asset_name_allowed_stats() noexcept;
    static void reset_asset_name_allowed_stats() noexcept;
 // Returns `name` verbatim when the gate is off; when on, rewrites a disallowed
 // derived name deterministically. An empty result means no identifier chars
 // survived, so the caller's existing "cannot derive" error path still fires.
    [[nodiscard]] static std::string make_asset_name_allowed_inline(std::string_view name);

private:
    void fire_cook(const ImportResult& result);
    [[nodiscard]] bool stage_file(const std::filesystem::path& source,
                                  const std::filesystem::path& destination,
                                  ImportResult& result, std::string* error) const;
    void stage_mesh_dependencies(const std::filesystem::path& source,
                                 const std::filesystem::path& destination,
                                 const std::filesystem::path& destination_directory,
                                 ImportResult& result, AssetMeta& meta) const;
    void record_product(const std::filesystem::path& staged, AssetMeta& meta) const;
    void record_reference(const std::filesystem::path& referenced, AssetMeta& meta) const;
    [[nodiscard]] std::filesystem::path resolve_staged_path(
        const std::filesystem::path& requested, ConflictPolicy policy, std::string* error) const;

    std::filesystem::path root_;
    std::filesystem::path cook_queue_;
    std::function<void(const ImportResult&)> cook_hook_;
};

} // namespace whale::editor
