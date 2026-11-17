#pragma once

#include "whale/asset/Hash.h"
#include "whale/editor/MaterialCompile.h"
#include "whale/editor/MaterialGraph.h"
#include "whale/editor/MaterialInstance.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace whale::editor {

// Coalesced graph snapshots. A gesture that emits many small edits under one label within
// the coalesce window becomes one undo entry, matching the E3 spec's "coalesced graph
// snapshot" rather than a command per mouse move.
class MaterialGraphHistory {
public:
    static constexpr u32 kMaxEntries = 64;
    static constexpr f64 kCoalesceSeconds = 0.4;

    struct Entry {
        std::string label;
        std::string before;
        std::string after;
        f64 time = 0.0;
    };

    void clear();
    void record(std::string label, std::string before, std::string after, f64 now);

    [[nodiscard]] bool can_undo() const { return cursor_ > 0; }
    [[nodiscard]] bool can_redo() const { return cursor_ < entries_.size(); }
    [[nodiscard]] std::string_view undo_name() const;
    [[nodiscard]] std::string_view redo_name() const;
    [[nodiscard]] usize size() const { return entries_.size(); }
    [[nodiscard]] usize cursor() const { return cursor_; }

    [[nodiscard]] bool undo(std::string& snapshot, std::string& label);
    [[nodiscard]] bool redo(std::string& snapshot, std::string& label);

private:
    std::vector<Entry> entries_;
    usize cursor_ = 0;
};

enum class MaterialCompileStatus : u8 {
    Idle,
    Pending,
    Ready,
    Failed,
};

// UI-independent authoring state: the document, selection, canvas view, undo, compile
// scheduling, diagnostics, and preview choice. The ImGui panel in MaterialPanel.cpp is a
// thin renderer over this class, which is what makes the E3 gate testable headlessly.
class MaterialEditorState {
public:
    static constexpr u32 kHistoryDepth = MaterialGraphHistory::kMaxEntries;
    static constexpr f64 kDebounceSeconds = MaterialCompileScheduler::kDebounceSeconds;

    MaterialEditorState();

    // Document
    void new_material(std::string name, f64 now = -1.0);
    // Builds the toon template used by the E3 acceptance gate.
    void author_toon_material(std::string name, f64 now = -1.0);
    [[nodiscard]] bool load_material(const std::filesystem::path& path, f64 now = -1.0,
                                     std::string* error = nullptr);
    [[nodiscard]] bool save_material(const std::filesystem::path& path,
                                     std::string* error = nullptr);
    [[nodiscard]] bool save_material(std::string* error = nullptr);

    // The panel advances this clock every frame; methods called with the default
    // negative time use it, so UI edits keep the debounce window meaningful.
    void set_clock(f64 now) { clock_ = now; }
    [[nodiscard]] f64 clock_now() const { return clock_; }

    [[nodiscard]] const MaterialGraph& graph() const { return graph_; }
    [[nodiscard]] MaterialGraph& graph() { return graph_; }
    [[nodiscard]] const std::filesystem::path& path() const { return path_; }
    [[nodiscard]] bool dirty() const { return dirty_; }
    void mark_saved();
    void set_name(std::string name);

    // Editing. Every structural mutation must go through edit() so undo, dirty state,
    // graph versioning, and the debounced compile all agree.
    template <typename Fn>
    bool edit(std::string_view label, Fn&& mutate, f64 now = -1.0) {
        if (now < 0.0) {
            now = clock_;
        }
        const std::string before = graph_.serialize();
        mutate(graph_);
        const std::string after = graph_.serialize();
        if (after == before) {
            return false;
        }
        history_.record(std::string(label), before, after, now);
        mark_edited(now);
        return true;
    }

    [[nodiscard]] bool add_node(MaterialNodeKind kind, Vec2 position, f64 now = -1.0,
                                MaterialGuid* created = nullptr);
    [[nodiscard]] bool remove_node(MaterialGuid node, f64 now = -1.0);
    [[nodiscard]] bool move_node(MaterialGuid node, Vec2 position, f64 now = -1.0);
    [[nodiscard]] bool connect(MaterialGuid from_node, std::string_view from_pin,
                               MaterialGuid to_node, std::string_view to_pin, f64 now = -1.0);
    [[nodiscard]] bool connect(MaterialGuid from_node, MaterialGuid from_pin,
                               MaterialGuid to_node, MaterialGuid to_pin, f64 now = -1.0);
    [[nodiscard]] bool disconnect(MaterialGuid edge, f64 now = -1.0);
    [[nodiscard]] bool set_parameter(MaterialGuid node, std::string name, f64 now = -1.0);
    [[nodiscard]] bool set_texture(MaterialGuid node, std::string texture, f64 now = -1.0);
    [[nodiscard]] bool set_value(MaterialGuid node, Vec4 value, f64 now = -1.0);
    [[nodiscard]] bool set_switch_default(MaterialGuid node, bool value, f64 now = -1.0);

    // Selection, clipboard, and canvas view.
    [[nodiscard]] const std::vector<MaterialGuid>& selection() const { return selection_; }
    void select_node(MaterialGuid node, bool additive = false);
    void toggle_node_selection(MaterialGuid node);
    void clear_selection();
    void select_all();
    [[nodiscard]] bool is_selected(MaterialGuid node) const;
    [[nodiscard]] bool copy_selection();
    [[nodiscard]] bool paste_clipboard(Vec2 offset = Vec2(24.0f, 24.0f), f64 now = -1.0);
    [[nodiscard]] bool delete_selection(f64 now = -1.0);
    [[nodiscard]] bool duplicate_selection(f64 now = -1.0);

    [[nodiscard]] Vec2 view_pan() const { return view_pan_; }
    void set_view_pan(Vec2 pan) { view_pan_ = pan; }
    [[nodiscard]] f32 view_zoom() const { return view_zoom_; }
    void set_view_zoom(f32 zoom);
    void reset_view();

    // Diagnostics focus: clicking a row centers the node and selects it.
    void focus_node(MaterialGuid node);
    [[nodiscard]] MaterialGuid focused_node() const { return focused_node_; }
    [[nodiscard]] MaterialGuid focused_pin() const { return focused_pin_; }

    // Undo/redo restore graph snapshots and trigger a recompile.
    [[nodiscard]] bool undo(f64 now = -1.0);
    [[nodiscard]] bool redo(f64 now = -1.0);
    [[nodiscard]] bool can_undo() const { return history_.can_undo(); }
    [[nodiscard]] bool can_redo() const { return history_.can_redo(); }
    [[nodiscard]] std::string_view undo_name() const { return history_.undo_name(); }
    [[nodiscard]] std::string_view redo_name() const { return history_.redo_name(); }

    // Compile
    void request_compile(f64 now = -1.0, bool immediate = false);
    // Advances the clock: runs a due compile in synchronous mode and collects a completed
    // worker result. Returns true when the displayed result changed.
    bool tick(f64 now);
    void start_worker();
    void stop_worker();
    void set_compiler(std::shared_ptr<MaterialCompiler> compiler);
    [[nodiscard]] MaterialCompileStatus compile_status() const { return compile_status_; }
    [[nodiscard]] const MaterialCompileResult& last_result() const { return last_result_; }
    [[nodiscard]] const MaterialCompileResult& last_good_result() const { return last_good_; }
    [[nodiscard]] bool stale() const { return stale_; }
    [[nodiscard]] u32 graph_version() const { return graph_version_; }
    [[nodiscard]] u32 last_compiled_version() const { return compiled_version_; }

    // Opt-in shader-map result admission (default OFF). keeps
    // the first result for a shader and only adds later code when its output
    // hash matches the kept shader; Whale has no FShaderMapResourceCode or
    // output hashes, so the analogue compares the result's source hash and
    // permutation key, de-duplicates stages by name, and sweeps structurally
    // orphaned kept results instead of asserting.
    void set_result_admission_enabled(bool enabled) noexcept;
    [[nodiscard]] bool result_admission_enabled() const noexcept;

    struct ResultAdmissionStats {
        u64 discarded_results = 0;
        u64 duplicate_stages_dropped = 0;
        u64 orphans_dropped = 0;
        u64 warnings = 0;
        u64 ensure_reports = 0;
    };
    [[nodiscard]] const ResultAdmissionStats& result_admission_stats() const noexcept;
    void reset_result_admission_stats() noexcept;

    // Drops a kept result that claims success but has a zero hash, no stages,
    // or an empty stage name/source. Returns true when an orphan was dropped.
    [[nodiscard]] bool sweep_orphaned_result();

    // Switches are UI overrides for the next compile, not saved in `.whalemat`.
    void set_switch_override(std::string name, bool value, f64 now = -1.0);
    void clear_switch_overrides(f64 now = -1.0);
    [[nodiscard]] const std::vector<std::pair<std::string, bool>>& switch_overrides() const {
        return switch_overrides_;
    }

    // Preview meshes: transient, never serialized (E3 spec: five meshes under the rig).
    static constexpr u32 kPreviewMeshCount = 5;
    [[nodiscard]] static const char* preview_mesh_name(u32 index);
    [[nodiscard]] u32 preview_mesh() const { return preview_mesh_; }
    void set_preview_mesh(u32 index);

    // Collections and instances used by the panel.
    [[nodiscard]] MaterialCollectionLibrary& collections() { return collections_; }
    [[nodiscard]] const MaterialCollectionLibrary& collections() const { return collections_; }
    [[nodiscard]] MaterialLibrary& library() { return library_; }
    [[nodiscard]] const MaterialLibrary& library() const { return library_; }
    [[nodiscard]] asset::AssetId library_material() const { return library_material_; }

    [[nodiscard]] const std::string& status() const { return status_; }
    void set_status(std::string status) { status_ = std::move(status); }

private:
    void mark_edited(f64 now);
    void sync_library();
    void apply_compile_result(MaterialCompileResult result);
    void reset_document(MaterialGraph graph, std::filesystem::path path);
    [[nodiscard]] MaterialCompileJob build_job() const;

    MaterialGraph graph_;
    std::filesystem::path path_;
    bool dirty_ = false;
    asset::Hash128 saved_hash_;

    MaterialGraphHistory history_;
    MaterialCompileScheduler scheduler_;
    MaterialCompileStatus compile_status_ = MaterialCompileStatus::Idle;
    MaterialCompileResult last_result_;
    MaterialCompileResult last_good_;
    bool stale_ = false;
    bool result_changed_ = false;
    u32 graph_version_ = 1;
    u32 compiled_version_ = 0;
    u32 latest_generation_ = 0;
    bool result_admission_enabled_ = false;
    ResultAdmissionStats admission_stats_;
    f64 clock_ = 0.0;
    std::vector<std::pair<std::string, bool>> switch_overrides_;

    std::vector<MaterialGuid> selection_;
    std::string clipboard_;
    Vec2 view_pan_{0.0f, 0.0f};
    f32 view_zoom_ = 1.0f;
    MaterialGuid focused_node_ = kInvalidMaterialGuid;
    MaterialGuid focused_pin_ = kInvalidMaterialGuid;
    u32 preview_mesh_ = 0;

    MaterialCollectionLibrary collections_;
    MaterialLibrary library_;
    asset::AssetId library_material_;

    std::string status_ = "No material open";
};

} // namespace whale::editor
