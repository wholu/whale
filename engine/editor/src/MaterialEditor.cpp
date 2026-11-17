#include "whale/editor/MaterialEditor.h"

#include "whale/core/Log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace whale::editor {
namespace {

std::string short_hash(const asset::Hash128& hash) {
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(hash.lo));
    return std::string(buffer);
}

} // namespace

void MaterialGraphHistory::clear() {
    entries_.clear();
    cursor_ = 0;
}

void MaterialGraphHistory::record(std::string label, std::string before, std::string after,
                                  f64 now) {
    if (before == after) {
        return;
    }
    // A repeated label inside the coalesce window extends the last gesture instead of
    // creating one undo step per frame (node drags, slider scrubs).
    if (cursor_ > 0 && cursor_ == entries_.size() &&
        entries_.back().label == label && now - entries_.back().time <= kCoalesceSeconds) {
        entries_.back().after = std::move(after);
        entries_.back().time = now;
        return;
    }
    if (cursor_ < entries_.size()) {
        entries_.erase(entries_.begin() + static_cast<isize>(cursor_), entries_.end());
    }
    if (entries_.size() >= kMaxEntries) {
        entries_.erase(entries_.begin());
        --cursor_;
    }
    entries_.push_back(Entry{std::move(label), std::move(before), std::move(after), now});
    cursor_ = entries_.size();
}

std::string_view MaterialGraphHistory::undo_name() const {
    return can_undo() ? entries_[cursor_ - 1].label : std::string_view{};
}

std::string_view MaterialGraphHistory::redo_name() const {
    return can_redo() ? entries_[cursor_].label : std::string_view{};
}

bool MaterialGraphHistory::undo(std::string& snapshot, std::string& label) {
    if (!can_undo()) {
        return false;
    }
    --cursor_;
    snapshot = entries_[cursor_].before;
    label = entries_[cursor_].label;
    return true;
}

bool MaterialGraphHistory::redo(std::string& snapshot, std::string& label) {
    if (!can_redo()) {
        return false;
    }
    snapshot = entries_[cursor_].after;
    label = entries_[cursor_].label;
    ++cursor_;
    return true;
}

MaterialEditorState::MaterialEditorState() {
    new_material("New Material");
}

void MaterialEditorState::reset_document(MaterialGraph graph, std::filesystem::path path) {
    graph_ = std::move(graph);
    path_ = std::move(path);
    dirty_ = false;
    saved_hash_ = asset::hash128(graph_.serialize());
    history_.clear();
    selection_.clear();
    clipboard_.clear();
    focused_node_ = kInvalidMaterialGuid;
    focused_pin_ = kInvalidMaterialGuid;
    view_pan_ = Vec2{0.0f, 0.0f};
    view_zoom_ = 1.0f;
    switch_overrides_.clear();
    ++graph_version_;
    compiled_version_ = 0;
    last_result_ = MaterialCompileResult{};
    last_good_ = MaterialCompileResult{};
    stale_ = false;
    compile_status_ = MaterialCompileStatus::Pending;
    latest_generation_ = 0;
    library_ = MaterialLibrary{};
    library_material_ = {};
    sync_library();
    status_ = "Opened " + graph_.name;
    request_compile(0.0, true);
}

void MaterialEditorState::sync_library() {
    if (library_material_ == asset::AssetId{}) {
        library_material_ = library_.add_base(graph_.name, graph_);
        return;
    }
    if (MaterialLibrary::BaseMaterial* base = library_.find_base(library_material_);
        base != nullptr) {
        base->name = graph_.name;
        base->graph = graph_;
    }
}

void MaterialEditorState::new_material(std::string name, f64 now) {
    if (now < 0.0) {
        now = clock_;
    }
    MaterialGraph graph;
    graph.reset(std::move(name));
    graph.id = asset::make_asset_id("material:" + graph.name);
    reset_document(std::move(graph), {});
    request_compile(now, true);
    status_ = "New material";
}

void MaterialEditorState::author_toon_material(std::string name, f64 now) {
    if (now < 0.0) {
        now = clock_;
    }
    MaterialGraph graph = make_toon_material(name);
    reset_document(std::move(graph), {});
    dirty_ = true;
    request_compile(now, true);
    status_ = "Authored toon material";
}

bool MaterialEditorState::load_material(const std::filesystem::path& path, f64 now,
                                        std::string* error) {
    if (now < 0.0) {
        now = clock_;
    }
    MaterialGraph graph;
    if (!graph.load(path, error)) {
        return false;
    }
    if (graph.id == asset::AssetId{}) {
        graph.id = asset::make_asset_id("material-path:" + path.generic_string());
    }
    reset_document(std::move(graph), path);
    request_compile(now, true);
    status_ = "Loaded " + path.filename().string();
    return true;
}

bool MaterialEditorState::save_material(const std::filesystem::path& path, std::string* error) {
    if (graph_.id == asset::AssetId{}) {
        graph_.id = asset::make_asset_id("material-path:" + path.generic_string());
    }
    if (!graph_.save(path, error)) {
        return false;
    }
    path_ = path;
    dirty_ = false;
    saved_hash_ = asset::hash128(graph_.serialize());
    status_ = "Saved " + path.filename().string();
    return true;
}

bool MaterialEditorState::save_material(std::string* error) {
    if (path_.empty()) {
        if (error != nullptr) {
            *error = "material has no path; use Save As";
        }
        return false;
    }
    return save_material(path_, error);
}

void MaterialEditorState::mark_saved() {
    dirty_ = false;
    saved_hash_ = asset::hash128(graph_.serialize());
}

void MaterialEditorState::set_name(std::string name) {
    edit("Rename Material", [name = std::move(name)](MaterialGraph& graph) {
        graph.name = name;
    });
}

void MaterialEditorState::mark_edited(f64 now) {
    ++graph_version_;
    dirty_ = true;
    sync_library();
    request_compile(now);
}

bool MaterialEditorState::add_node(MaterialNodeKind kind, Vec2 position, f64 now,
                                   MaterialGuid* created) {
    MaterialEditResult result;
    const bool changed = edit(
        "Add Node",
        [&](MaterialGraph& graph) { result = graph.add_node(kind, position, created); }, now);
    if (!changed && !result.ok) {
        status_ = result.message;
    }
    return result.ok;
}

bool MaterialEditorState::remove_node(MaterialGuid node, f64 now) {
    MaterialEditResult result;
    const bool changed =
        edit("Delete Node", [&](MaterialGraph& graph) { result = graph.remove_node(node); }, now);
    if (!changed && !result.ok) {
        status_ = result.message;
    }
    if (result.ok) {
        selection_.erase(std::remove(selection_.begin(), selection_.end(), node),
                         selection_.end());
    }
    return result.ok;
}

bool MaterialEditorState::move_node(MaterialGuid node, Vec2 position, f64 now) {
    MaterialEditResult result;
    const bool changed = edit(
        "Move Node", [&](MaterialGraph& graph) { result = graph.move_node(node, position); }, now);
    if (!changed && !result.ok) {
        status_ = result.message;
    }
    return result.ok;
}

bool MaterialEditorState::connect(MaterialGuid from_node, std::string_view from_pin,
                                  MaterialGuid to_node, std::string_view to_pin, f64 now) {
    MaterialEditResult result;
    edit(
        "Connect Pins",
        [&](MaterialGraph& graph) {
            result = graph.connect(from_node, from_pin, to_node, to_pin);
        },
        now);
    status_ = result.ok ? "Connected" : result.message;
    return result.ok;
}

bool MaterialEditorState::connect(MaterialGuid from_node, MaterialGuid from_pin,
                                  MaterialGuid to_node, MaterialGuid to_pin, f64 now) {
    MaterialEditResult result;
    edit(
        "Connect Pins",
        [&](MaterialGraph& graph) {
            result = graph.connect(from_node, from_pin, to_node, to_pin);
        },
        now);
    status_ = result.ok ? "Connected" : result.message;
    return result.ok;
}

bool MaterialEditorState::disconnect(MaterialGuid edge, f64 now) {
    MaterialEditResult result;
    edit("Disconnect", [&](MaterialGraph& graph) { result = graph.disconnect(edge); }, now);
    status_ = result.ok ? "Disconnected" : result.message;
    return result.ok;
}

bool MaterialEditorState::set_parameter(MaterialGuid node, std::string name, f64 now) {
    MaterialEditResult result;
    edit("Edit Parameter",
         [&](MaterialGraph& graph) { result = graph.set_parameter(node, std::move(name)); }, now);
    status_ = result.ok ? "Parameter renamed" : result.message;
    return result.ok;
}

bool MaterialEditorState::set_texture(MaterialGuid node, std::string texture, f64 now) {
    MaterialEditResult result;
    edit("Edit Texture",
         [&](MaterialGraph& graph) { result = graph.set_texture(node, std::move(texture)); }, now);
    status_ = result.ok ? "Texture set" : result.message;
    return result.ok;
}

bool MaterialEditorState::set_value(MaterialGuid node, Vec4 value, f64 now) {
    MaterialEditResult result;
    edit("Edit Value", [&](MaterialGraph& graph) { result = graph.set_value(node, value); }, now);
    return result.ok;
}

bool MaterialEditorState::set_switch_default(MaterialGuid node, bool value, f64 now) {
    MaterialEditResult result;
    edit("Toggle Switch",
         [&](MaterialGraph& graph) { result = graph.set_switch_default(node, value); }, now);
    return result.ok;
}

void MaterialEditorState::select_node(MaterialGuid node, bool additive) {
    if (node != kInvalidMaterialGuid && graph_.find_node(node) == nullptr) {
        return;
    }
    if (!additive) {
        selection_.clear();
    }
    if (node == kInvalidMaterialGuid) {
        return;
    }
    const auto found = std::find(selection_.begin(), selection_.end(), node);
    if (found == selection_.end()) {
        selection_.push_back(node);
    }
    focused_node_ = node;
}

void MaterialEditorState::toggle_node_selection(MaterialGuid node) {
    const auto found = std::find(selection_.begin(), selection_.end(), node);
    if (found != selection_.end()) {
        selection_.erase(found);
        if (focused_node_ == node) {
            focused_node_ = selection_.empty() ? kInvalidMaterialGuid : selection_.back();
        }
        return;
    }
    selection_.push_back(node);
    focused_node_ = node;
}

void MaterialEditorState::clear_selection() {
    selection_.clear();
    focused_node_ = kInvalidMaterialGuid;
    focused_pin_ = kInvalidMaterialGuid;
}

void MaterialEditorState::select_all() {
    selection_.clear();
    for (const MaterialNode& node : graph_.nodes()) {
        selection_.push_back(node.id);
    }
}

bool MaterialEditorState::is_selected(MaterialGuid node) const {
    return std::find(selection_.begin(), selection_.end(), node) != selection_.end();
}

bool MaterialEditorState::copy_selection() {
    if (selection_.empty()) {
        status_ = "Nothing selected";
        return false;
    }
    clipboard_ = graph_.copy_subgraph(selection_);
    status_ = "Copied " + std::to_string(selection_.size()) + " node(s)";
    return !clipboard_.empty();
}

bool MaterialEditorState::paste_clipboard(Vec2 offset, f64 now) {
    if (clipboard_.empty()) {
        status_ = "Clipboard is empty";
        return false;
    }
    std::vector<MaterialGuid> pasted;
    MaterialEditResult result;
    const bool changed = edit(
        "Paste",
        [&](MaterialGraph& graph) { result = graph.paste_subgraph(clipboard_, offset, &pasted); },
        now);
    if (!result.ok) {
        status_ = result.message;
        return false;
    }
    if (changed) {
        selection_ = pasted;
        focused_node_ = pasted.empty() ? kInvalidMaterialGuid : pasted.front();
        status_ = "Pasted " + std::to_string(pasted.size()) + " node(s)";
    }
    return changed;
}

bool MaterialEditorState::delete_selection(f64 now) {
    if (selection_.empty()) {
        return false;
    }
    std::vector<MaterialGuid> targets = selection_;
    bool removed_any = false;
    const bool changed = edit(
        "Delete Selection",
        [&](MaterialGraph& graph) {
            for (const MaterialGuid node : targets) {
                if (graph.remove_node(node).ok) {
                    removed_any = true;
                }
            }
        },
        now);
    if (changed) {
        clear_selection();
        status_ = "Deleted selection";
    }
    return changed && removed_any;
}

bool MaterialEditorState::duplicate_selection(f64 now) {
    if (selection_.empty()) {
        return false;
    }
    const std::string subgraph = graph_.copy_subgraph(selection_);
    std::vector<MaterialGuid> pasted;
    MaterialEditResult result;
    const bool changed = edit(
        "Duplicate Selection",
        [&](MaterialGraph& graph) {
            result = graph.paste_subgraph(subgraph, Vec2(36.0f, 36.0f), &pasted);
        },
        now);
    if (changed) {
        selection_ = pasted;
        focused_node_ = pasted.empty() ? kInvalidMaterialGuid : pasted.front();
        status_ = "Duplicated selection";
    }
    return changed;
}

void MaterialEditorState::set_view_zoom(f32 zoom) {
    view_zoom_ = std::clamp(zoom, 0.25f, 2.5f);
}

void MaterialEditorState::reset_view() {
    view_pan_ = Vec2{0.0f, 0.0f};
    view_zoom_ = 1.0f;
}

void MaterialEditorState::focus_node(MaterialGuid node) {
    const MaterialNode* found = graph_.find_node(node);
    if (found == nullptr) {
        return;
    }
    selection_.clear();
    selection_.push_back(node);
    focused_node_ = node;
    // Put the node's center at the origin of the canvas view; the panel adds its own
    // half-size translation when drawing.
    view_pan_ = found->position * -view_zoom_;
}

bool MaterialEditorState::undo(f64 now) {
    if (now < 0.0) {
        now = clock_;
    }
    std::string snapshot;
    std::string label;
    if (!history_.undo(snapshot, label)) {
        return false;
    }
    MaterialGraph restored;
    std::string error;
    if (!MaterialGraph::parse(snapshot, restored, &error)) {
        status_ = "Undo failed: " + error;
        return false;
    }
    graph_ = std::move(restored);
    ++graph_version_;
    dirty_ = true;
    sync_library();
    selection_.erase(std::remove_if(selection_.begin(), selection_.end(),
                                    [this](MaterialGuid node) {
                                        return graph_.find_node(node) == nullptr;
                                    }),
                     selection_.end());
    if (graph_.find_node(focused_node_) == nullptr) {
        focused_node_ = kInvalidMaterialGuid;
    }
    request_compile(now, true);
    status_ = "Undo " + label;
    return true;
}

bool MaterialEditorState::redo(f64 now) {
    if (now < 0.0) {
        now = clock_;
    }
    std::string snapshot;
    std::string label;
    if (!history_.redo(snapshot, label)) {
        return false;
    }
    MaterialGraph restored;
    std::string error;
    if (!MaterialGraph::parse(snapshot, restored, &error)) {
        status_ = "Redo failed: " + error;
        return false;
    }
    graph_ = std::move(restored);
    ++graph_version_;
    dirty_ = true;
    sync_library();
    selection_.erase(std::remove_if(selection_.begin(), selection_.end(),
                                    [this](MaterialGuid node) {
                                        return graph_.find_node(node) == nullptr;
                                    }),
                     selection_.end());
    if (graph_.find_node(focused_node_) == nullptr) {
        focused_node_ = kInvalidMaterialGuid;
    }
    request_compile(now, true);
    status_ = "Redo " + label;
    return true;
}

MaterialCompileJob MaterialEditorState::build_job() const {
    MaterialCompileJob job;
    job.graph = graph_;
    job.switch_overrides = switch_overrides_;
    job.collections = collections_.hashes_for(graph_);
    return job;
}

void MaterialEditorState::request_compile(f64 now, bool immediate) {
    if (now < 0.0) {
        now = clock_;
    }
    // Immediate requests set the deadline in the past, so the next tick runs them without
    // waiting a frame. Debounced requests keep the spec's 300 ms window.
    const f64 request_time = immediate ? now - kDebounceSeconds : now;
    latest_generation_ = scheduler_.request(build_job(), request_time);
    compile_status_ = MaterialCompileStatus::Pending;
}

void MaterialEditorState::set_result_admission_enabled(bool enabled) noexcept {
    result_admission_enabled_ = enabled;
}

bool MaterialEditorState::result_admission_enabled() const noexcept {
    return result_admission_enabled_;
}

const MaterialEditorState::ResultAdmissionStats&
MaterialEditorState::result_admission_stats() const noexcept {
    return admission_stats_;
}

void MaterialEditorState::reset_result_admission_stats() noexcept {
    admission_stats_ = {};
}

bool MaterialEditorState::sweep_orphaned_result() {
    if (!result_admission_enabled_ || !last_good_.success) {
        return false;
    }
    bool orphan = last_good_.source_hash == asset::Hash128{} || last_good_.stages.empty();
    for (const MaterialStageSource& stage : last_good_.stages) {
        if (stage.name.empty() || stage.source.empty()) {
            orphan = true;
            break;
        }
    }
    if (!orphan) {
        return false;
    }
    ++admission_stats_.orphans_dropped;
    ++admission_stats_.warnings;
    WHALE_LOG_WARN("material.admission",
                   "dropped an orphaned kept compile result {} (no usable stage code)",
                   short_hash(last_good_.source_hash));
    if (admission_stats_.ensure_reports == 0) {
        ++admission_stats_.ensure_reports;
        WHALE_LOG_WARN("material.admission",
                       "shader map code was unreferenced; this is reported once per session");
    }
    last_good_ = MaterialCompileResult{};
    return true;
}

void MaterialEditorState::apply_compile_result(MaterialCompileResult result) {
    if (result.success && result_admission_enabled_) {

        // output hash, code follows the keep decision, and a stale hash is
        // dropped with a warning instead of an assert. Whale has no shader
        // output hashes, so source hash + permutation key and stage names are
        // the available identity.
        (void)sweep_orphaned_result();
        if (last_good_.success && result.source_hash == last_good_.source_hash &&
            result.permutation_key == last_good_.permutation_key) {
            bool divergent = false;
            for (const MaterialStageSource& stage : result.stages) {
                const MaterialStageSource* kept = last_good_.stage(stage.name);
                if (kept != nullptr &&
                    (kept->source != stage.source || kept->language != stage.language)) {
                    divergent = true;
                    break;
                }
            }
            if (divergent) {
                ++admission_stats_.discarded_results;
                ++admission_stats_.warnings;
                WHALE_LOG_WARN("material.admission",
                               "discarded a compile result whose stage code differs from the kept shader {}",
                               short_hash(result.source_hash));
                last_result_ = std::move(result);
                status_ = "Discarded divergent compile result " + short_hash(last_result_.source_hash);
                result_changed_ = true;
                return;
            }
        }
        // The map keeps the first stage for a name within one result.
        std::vector<MaterialStageSource> unique_stages;
        unique_stages.reserve(result.stages.size());
        usize duplicate_stages = 0;
        for (const MaterialStageSource& stage : result.stages) {
            const bool duplicate =
                std::any_of(unique_stages.begin(), unique_stages.end(),
                            [&stage](const MaterialStageSource& kept) { return kept.name == stage.name; });
            if (duplicate) {
                ++duplicate_stages;
                continue;
            }
            unique_stages.push_back(stage);
        }
        if (duplicate_stages != 0) {
            admission_stats_.duplicate_stages_dropped += duplicate_stages;
            ++admission_stats_.warnings;
            WHALE_LOG_WARN("material.admission",
                           "dropped {} duplicate compile stage(s); kept the first per name",
                           duplicate_stages);
            result.stages = std::move(unique_stages);
        }
    }
    last_result_ = std::move(result);
    if (last_result_.success) {
        last_good_ = last_result_;
        stale_ = false;
        compile_status_ = MaterialCompileStatus::Ready;
        compiled_version_ = graph_version_;
        status_ = "Compiled " + short_hash(last_result_.source_hash) + " (" +
                  std::to_string(last_result_.stages.size()) + " stage(s), " +
                  std::to_string(last_result_.parameters.size()) + " param(s))";
    } else {
        // Failure keeps the last good shader and marks the material stale.
        stale_ = true;
        compile_status_ = MaterialCompileStatus::Failed;
        const MaterialDiagnostic* first = last_result_.first_error();
        status_ = first != nullptr ? "Compile failed: " + first->message : "Compile failed";
    }
    result_changed_ = true;
}

bool MaterialEditorState::tick(f64 now) {
    result_changed_ = false;
    if (!scheduler_.worker_running()) {
        (void)scheduler_.run_due(now);
    }
    std::optional<MaterialCompileResult> result = scheduler_.take_result();
    if (result.has_value() && result->generation == latest_generation_) {
        apply_compile_result(std::move(*result));
    }
    return result_changed_;
}

void MaterialEditorState::start_worker() {
    scheduler_.start_worker();
}

void MaterialEditorState::stop_worker() {
    scheduler_.stop_worker();
}

void MaterialEditorState::set_compiler(std::shared_ptr<MaterialCompiler> compiler) {
    scheduler_.set_compiler(std::move(compiler));
}

void MaterialEditorState::set_switch_override(std::string name, bool value, f64 now) {
    if (now < 0.0) {
        now = clock_;
    }
    for (auto& [existing_name, existing_value] : switch_overrides_) {
        if (existing_name == name) {
            existing_value = value;
            request_compile(now);
            return;
        }
    }
    switch_overrides_.emplace_back(std::move(name), value);
    request_compile(now);
}

void MaterialEditorState::clear_switch_overrides(f64 now) {
    if (now < 0.0) {
        now = clock_;
    }
    if (switch_overrides_.empty()) {
        return;
    }
    switch_overrides_.clear();
    request_compile(now);
}

void MaterialEditorState::set_preview_mesh(u32 index) {
    preview_mesh_ = index < kPreviewMeshCount ? index : 0;
}

const char* MaterialEditorState::preview_mesh_name(u32 index) {
    static constexpr const char* kNames[kPreviewMeshCount] = {"Sphere", "Cube", "Plane",
                                                              "Cylinder", "Cone"};
    return kNames[index < kPreviewMeshCount ? index : 0];
}

} // namespace whale::editor
