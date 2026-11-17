#pragma once

#include "whale/core/Config.h"
#include "whale/editor/AssetMeta.h"
#include "whale/editor/ImportSettings.h"
#include "whale/editor/UndoStack.h"

#include <filesystem>
#include <string>
#include <vector>

namespace whale::editor {

class ImportPipeline;

// Undoable edit session for one asset's import options. Every mutation runs the
// real reimport path; the previous sidecar and product bytes are snapshotted
// first, so a failed import restores both the settings and the staged files.
//
// The session must outlive the UndoStack entries it records. EditorApp owns both
// for the lifetime of an asset selection, which is the same contract as the
// inspector's value-edit closures.
class ImportSettingsSession {
public:
    ImportSettingsSession(ImportPipeline& pipeline, UndoStack& undo);

    [[nodiscard]] bool open(const std::filesystem::path& meta_path, std::string* error = nullptr);
    [[nodiscard]] bool is_open() const { return opened_; }
    [[nodiscard]] const std::filesystem::path& meta_path() const { return meta_path_; }
    [[nodiscard]] const AssetMeta& meta() const { return meta_; }
    [[nodiscard]] const ImportOptions& options() const { return meta_.options; }
    [[nodiscard]] u32 apply_count() const { return apply_count_; }

    [[nodiscard]] bool apply(const ImportOptions& options, std::string* error = nullptr);
    [[nodiscard]] bool set_material_class(MaterialClass material_class, std::string* error = nullptr);
    [[nodiscard]] bool set_mesh_scale(f32 scale, std::string* error = nullptr);
    [[nodiscard]] bool set_lod_bias(f32 lod_bias, std::string* error = nullptr);

    // Convenience delegates over the shared stack; returns false when there is
    // no history or the stack is applying.
    [[nodiscard]] bool undo();
    [[nodiscard]] bool redo();

private:
    struct FileSnapshot {
        std::filesystem::path path;
        bool existed = false;
        std::vector<u8> bytes;
    };

    [[nodiscard]] std::vector<FileSnapshot> snapshot_files() const;
    [[nodiscard]] bool restore_files(const std::vector<FileSnapshot>& snapshots, std::string* error) const;
    [[nodiscard]] std::filesystem::path resolve(const std::string& relative) const;
    [[nodiscard]] bool apply_impl(const ImportOptions& options, bool record_history, std::string* error);

    ImportPipeline& pipeline_;
    UndoStack& undo_;
    std::filesystem::path meta_path_;
    AssetMeta meta_;
    bool opened_ = false;
    u32 apply_count_ = 0;
};

} // namespace whale::editor
