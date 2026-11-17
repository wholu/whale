// AnimGraphPanelDocument.cpp - undo/redo, source loading, the toolbar and the file round-trip.
//
// Split out of engine/editor/src/AnimGraphPanel.cpp by the module-layout split
// lane. The member bodies moved verbatim; the class now lives in
// AnimGraphPanelImpl.h and the shared helpers in AnimGraphPanelSupport.h.

#include "whale/editor/EditorContext.h"

#include "whale/animation/Pose.h"
#include "whale/core/Log.h"
#include "whale/editor/AnimGraphDocument.h"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// The class and the shared helpers live in headers that open and close `namespace whale::editor`
// themselves, so both includes stay outside any namespace: re-opening `whale::editor` nested inside
// itself breaks the definition of `AnimGraphPanel::` members.
#include "AnimGraphPanelImpl.h"
#include "AnimGraphPanelSupport.h"

namespace whale::editor {

    void AnimGraphPanel::touch_graph() {
        graph_dirty_ = true;
        dirty_ = true;
    }

    void AnimGraphPanel::record_undo() {
        std::string snapshot = frame_snapshot_.empty() ? document_.save_json() : frame_snapshot_;
        if (!undo_.empty() && undo_.back() == snapshot) {
            return;
        }
        undo_.push_back(std::move(snapshot));
        if (undo_.size() > kUndoLimit) {
            undo_.erase(undo_.begin());
        }
        redo_.clear();
    }

    void AnimGraphPanel::undo() {
        if (undo_.empty()) {
            return;
        }
        redo_.push_back(document_.save_json());
        const std::string snapshot = undo_.back();
        undo_.pop_back();
        std::string error;
        if (document_.restore(snapshot, &error)) {
            selected_node_ = 0;
            frame_snapshot_.clear();
            touch_graph();
            status_ = "Undo";
        } else {
            status_ = error;
        }
    }

    void AnimGraphPanel::redo() {
        if (redo_.empty()) {
            return;
        }
        undo_.push_back(document_.save_json());
        const std::string snapshot = redo_.back();
        redo_.pop_back();
        std::string error;
        if (document_.restore(snapshot, &error)) {
            selected_node_ = 0;
            frame_snapshot_.clear();
            touch_graph();
            status_ = "Redo";
        } else {
            status_ = error;
        }
    }

    void AnimGraphPanel::recompile(EditorContext& context) {
        (void)context;
        graph_dirty_ = false;
        compile_error_.clear();
        if (!preview_.has_source()) {
            compile_error_ = "Load a glTF source with a skeleton to preview.";
            return;
        }
        std::string error;
        if (preview_.compile(document_, &error)) {
            for (const auto& entry : live_floats_) {
                preview_.set_float(entry.first, entry.second);
            }
            for (const auto& entry : live_bools_) {
                preview_.set_bool(entry.first, entry.second);
            }
            status_ = "Compiled " + std::to_string(preview_.compiled_graph().graph().node_count()) +
                      " runtime nodes";
        } else {
            compile_error_ = error.empty() ? "Compilation failed" : error;
            status_ = compile_error_;
        }
    }

    bool AnimGraphPanel::load_source(EditorContext& context, const std::filesystem::path& path) {
        std::string error;
        if (!preview_.load_source(path, &error)) {
            compile_error_ = error.empty() ? "Failed to load animation source" : error;
            status_ = compile_error_;
            return false;
        }
        document_.set_source(stored_source(context, path));
        live_floats_.clear();
        live_bools_.clear();
        pose_valid_ = false;
        selected_node_ = 0;
        frame_snapshot_.clear();
        dirty_ = true;
        graph_dirty_ = true;
        recompile(context);
        return true;
    }

    void AnimGraphPanel::new_document(EditorContext& context) {
        const std::string source = document_.source();
        document_ = AnimGraphDocument::make_empty();
        document_.set_name("Untitled");
        document_.set_source(source);
        undo_.clear();
        redo_.clear();
        selected_node_ = 0;
        frame_snapshot_.clear();
        dirty_ = false;
        graph_dirty_ = true;
        file_path_.clear();
        status_ = "New animation graph";
        if (preview_.has_source()) {
            recompile(context);
        }
    }

    void AnimGraphPanel::draw_toolbar(EditorContext& context) {
        if (ImGui::Button("New")) {
            new_document(context);
        }
        ImGui::SameLine();
        if (ImGui::Button("Open")) {
            open_file(context);
        }
        ImGui::SameLine();
        if (ImGui::Button("Save")) {
            save_file();
        }
        ImGui::SameLine();
        if (ImGui::Button("Undo") && !undo_.empty()) {
            undo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Redo") && !redo_.empty()) {
            redo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Compile")) {
            graph_dirty_ = true;
            recompile(context);
        }
        ImGui::SameLine();
        ImGui::Checkbox("Auto", &auto_compile_);
        ImGui::SameLine();
        ImGui::TextDisabled("|");
        ImGui::SameLine();
        ImGui::TextUnformatted(dirty_ ? "unsaved changes" : "saved");
        if (!status_.empty()) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", status_.c_str());
        }
        if (!compile_error_.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", compile_error_.c_str());
        }

        ImGui::SetNextItemWidth(320.0f);
        if (ImGui::InputText("##anim_path", path_buffer_, sizeof(path_buffer_),
                             ImGuiInputTextFlags_EnterReturnsTrue)) {
            save_file();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s", file_path_.empty() ? "(not saved)" : file_path_.string().c_str());
    }

    void AnimGraphPanel::open_file(EditorContext& context) {
        AnimGraphDocument loaded;
        std::string error;
        if (!loaded.load(path_buffer_, &error)) {
            compile_error_ = error;
            return;
        }
        document_ = std::move(loaded);
        file_path_ = path_buffer_;
        undo_.clear();
        redo_.clear();
        dirty_ = false;
        graph_dirty_ = true;
        selected_node_ = 0;
        frame_snapshot_.clear();
        status_ = "Opened " + file_path_.string();
        if (!document_.source().empty()) {
            const std::filesystem::path source = resolve_source(context, document_.source());
            if (!source.empty() && source.generic_string() != preview_.source_path()) {
                (void)load_source(context, source);
            } else if (preview_.has_source()) {
                recompile(context);
            }
        }
    }

    void AnimGraphPanel::save_file() {
        if (path_buffer_[0] == '\0') {
            compile_error_ = "Enter a save path";
            return;
        }
        const std::filesystem::path path(path_buffer_);
        std::error_code error_code;
        if (path.has_parent_path()) {
            std::filesystem::create_directories(path.parent_path(), error_code);
        }
        std::string error;
        if (!document_.save(path, &error)) {
            compile_error_ = error;
            return;
        }
        file_path_ = path;
        dirty_ = false;
        status_ = "Saved " + path.string();
    }

    void AnimGraphPanel::draw_source_row(EditorContext& context) {
        const std::vector<AssetEntry>& entries = context.assets.entries();
        const char* label = document_.source().empty() ? "<select glTF>" : document_.source().c_str();
        ImGui::SetNextItemWidth(340.0f);
        if (ImGui::BeginCombo("##anim_source", label)) {
            for (const AssetEntry& entry : entries) {
                if (entry.kind != AssetKind::Gltf) {
                    continue;
                }
                const std::string relative = entry.relative.generic_string();
                const bool selected = document_.source() == relative;
                if (ImGui::Selectable(relative.c_str(), selected)) {
                    (void)load_source(context, entry.path);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Reload source")) {
            const std::filesystem::path path = resolve_source(context, document_.source());
            if (!path.empty()) {
                (void)load_source(context, path);
            }
        }
        ImGui::SameLine();
        if (preview_.has_source()) {
            ImGui::TextDisabled("%zu bones, %zu clips", preview_.skeleton().bone_count(),
                                preview_.clips().size());
        } else {
            ImGui::TextDisabled("no preview source");
        }
    }


} // namespace whale::editor
