#pragma once

#include "whale/asset/AssetId.h"
#include "whale/asset/Hash.h"
#include "whale/core/Config.h"
#include "whale/editor/AssetGraph.h"
#include "whale/editor/AssetMeta.h"
#include "whale/editor/AssetValidation.h"

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace whale::editor {

class ImportPipeline;

enum class AssetKind : u8 {
    Unknown,
    Gltf,
    Image,
    Scene,
    Prefab,
    Material,
    Text,
};

struct AssetEntry {
    std::filesystem::path path;
    std::filesystem::path relative;
    AssetKind kind = AssetKind::Unknown;
    u64 size = 0;
};

// One imported asset as reconstructed from its .whalemeta sidecar. `meta` keeps
// the on-disk relative strings; the absolute paths are convenience for IO.
struct AssetRecord {
    AssetMeta meta;
    std::filesystem::path meta_path;
    std::filesystem::path source_path;
    std::filesystem::path staged_path;
    AssetKind kind = AssetKind::Unknown;
    bool source_exists = false;
    asset::Hash128 source_hash;
    u64 source_size = 0;
};

struct SidecarError {
    std::filesystem::path path;
    std::string message;
};

// Reimport matrix. Precedence is Missing/Orphaned over Changed over Unchanged.
enum class ReimportState : u8 {
    Unchanged = 0,
    Changed = 1,
    Missing = 2,
    Orphaned = 3,
};

[[nodiscard]] std::string_view reimport_state_name(ReimportState state);

enum class ReimportReason : u8 {
    SourceHashChanged = 0,
    SourceSizeChanged = 1,
    ImporterVersionChanged = 2,
    OptionsHashMismatch = 3,
    ProductMissing = 4,
    ProductChanged = 5,
    ProductUnreadable = 6,
    SourceMissing = 7,
    NoProducts = 8,
    DanglingRecord = 9,
};

[[nodiscard]] std::string_view reimport_reason_name(ReimportReason reason);

struct ReimportStatus {
    asset::AssetId asset;
    std::filesystem::path meta_path;
    std::string source_path;
    std::string staged_path;
    ReimportState state = ReimportState::Unchanged;
    std::vector<ReimportReason> reasons;

    [[nodiscard]] bool needs_reimport() const { return state == ReimportState::Changed; }
};

struct ReimportReport {
    u32 scanned = 0;
    u32 unchanged = 0;
    u32 changed = 0;
    u32 missing = 0;
    u32 orphaned = 0;
    std::vector<ReimportStatus> assets; // sorted by packed sidecar path
};

struct ReimportRun {
    u32 requested = 0;
    u32 reimported = 0;
    u32 skipped = 0;
    u32 failed = 0;
    std::vector<std::filesystem::path> reimported_meta;
    std::vector<std::string> errors;
};

// Recursive scan of the project's assets/ directory. Paths are the source of
// truth. Sidecars add stable ids, the dependency graph, and the reimport matrix;
// no second asset index is kept.
class AssetDatabase {
public:
    void set_root(std::filesystem::path root);
    [[nodiscard]] const std::filesystem::path& root() const { return root_; }

    // Scans files, loads sidecars, and rebuilds the dependency graph.
    void refresh();
    [[nodiscard]] const std::vector<AssetEntry>& entries() const { return entries_; }
    [[nodiscard]] usize count(AssetKind kind) const;

    [[nodiscard]] const std::vector<AssetRecord>& records() const { return records_; }
    [[nodiscard]] const std::vector<SidecarError>& sidecar_errors() const { return sidecar_errors_; }
    [[nodiscard]] const AssetGraph& graph() const { return graph_; }
    [[nodiscard]] std::vector<const AssetRecord*> records_for(asset::AssetId id) const;

    // Classifies every sidecar against its source and staged products.
    [[nodiscard]] ReimportReport detect_reimport() const;

    // Reimports exactly the supplied sidecars. Unlisted products are untouched.
    ReimportRun reimport(ImportPipeline& pipeline, const std::vector<std::filesystem::path>& meta_paths,
                         std::string* error = nullptr);
    // Detects changed records and reimports those only. Missing and orphaned
    // records are reported but never passed to the pipeline.
    ReimportRun reimport_changed(ImportPipeline& pipeline, std::string* error = nullptr);
    // reimport_changed() plus the dependency closure: wave 0 is the changed set,
    // and wave k+1 reimports the records whose references name a product a wave-k
    // reimport actually rebuilt. Because reimport() refreshes before returning,
    // every wave stages against the products its predecessors wrote. Skipped and
    // failed records do not ripple, and a record is passed to the pipeline at
    // most once, so reference cycles terminate.
    ReimportRun reimport_changed_with_dependents(ImportPipeline& pipeline,
                                                 std::string* error = nullptr);

    [[nodiscard]] AssetValidationResult
    validate(const AssetValidationOptions& options = AssetValidationOptions{}) const;

    [[nodiscard]] static AssetKind classify(const std::filesystem::path& path);
    [[nodiscard]] static std::string_view kind_name(AssetKind kind);

private:
    void rebuild_records();
    void rebuild_graph();
    [[nodiscard]] std::filesystem::path resolve_meta_path(const std::string& relative) const;
    [[nodiscard]] std::vector<std::string> products_of(const AssetMeta& meta) const;

    std::filesystem::path root_;
    std::vector<AssetEntry> entries_;
    std::vector<AssetRecord> records_;
    std::vector<SidecarError> sidecar_errors_;
    AssetGraph graph_;
};

// in Whale
// FindNodeReferences lists exact/prefix matches
// first because a node named exactly by the query could otherwise sort past a
// caller's cutoff. The behavior is opt-in and process-wide, default OFF: hosts
// keep their byte-identical legacy vectors until a test or host opts in.
void set_ranked_asset_search_enabled(bool enabled) noexcept;
[[nodiscard]] bool ranked_asset_search_enabled() noexcept;

// Shared ranked matcher. `candidates` arrive in stable palette/path order (as
// produced by AssetDatabase::refresh); the returned pointers are filtered and
// concatenated by bucket: exact > menu-name prefix > other substring matches.
// Candidate order is preserved within each bucket. No on-disk, ABI, or wire
// format changes: this is a side helper over existing AssetEntry objects.
[[nodiscard]] std::vector<const AssetEntry*>
ranked_asset_entries(const std::vector<const AssetEntry*>& candidates, std::string_view query);

} // namespace whale::editor
