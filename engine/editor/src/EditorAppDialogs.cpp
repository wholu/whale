// EditorAppDialogs.cpp - The import and recovery dialogs.
//
// Split out of engine/editor/src/EditorApp.cpp by the module-layout split lane. The
// definitions moved verbatim; EditorApp::Impl now lives in EditorAppImpl.h.

#include "whale/editor/EditorApp.h"

#include "whale/automation/AutomationServer.h"
#include "whale/automation/AutomationSession.h"
#include "whale/core/Log.h"
#include "whale/editor/AssetMeta.h"
#include "whale/editor/AssetRecovery.h"
#include "whale/editor/BlueprintSession.h"
#include "whale/editor/ContentBrowser.h"
#include "whale/editor/EditorComponents.h"
#include "whale/editor/EditorContext.h"
#include "whale/editor/EditorLayout.h"
#include "whale/editor/EditorScene.h"
#if defined(WHALE_EDITOR_LIVE_CODING)
#include "whale/editor/EditorLiveCoding.h"
#endif
#include "whale/editor/FileDialog.h"
#include "whale/editor/Gizmo.h"
#include "whale/editor/ImportPipeline.h"
#include "whale/editor/ImportSettings.h"
#include "whale/editor/Landscape.h"
#include "whale/editor/MaterialEditor.h"
#include "whale/editor/MosaicView.h"
#include "whale/editor/MotionEditor.h"
#include "whale/editor/PlaySession.h"
#include "whale/editor/Prefab.h"
#include "whale/editor/SceneDocument.h"
#include "whale/editor/SceneEdit.h"
#include "whale/editor/Selection.h"
#include "whale/editor/Sequence.h"
#include "whale/editor/Sequencer.h"
#include "whale/editor/ThumbnailCache.h"
#include "whale/editor/UndoStack.h"
#include "whale/editor/ViewportRenderer.h"
#include "whale/editor/reflect/Property.h"
#include "whale/sprout/EditorSession.h"
#include "whale/platform/Event.h"
#include "whale/platform/Window.h"
#include "whale/renderer/Camera.h"
#include "whale/rhi/Device.h"
#include "whale/scene/Scene.h"
#include "whale/ui/ImGuiLayer.h"
#include "whale/golden/Image.h"
#include "whale/ui/UiRenderer.h"
#include "whale/ui/UiTheme.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace whale::editor {

#include "EditorAppImpl.h"

void EditorApp::Impl::draw_shortcuts() {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) {
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F5, false)) {
        start_play();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F6, false)) {
        play_session.pause();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F7, false)) {
        play_session.stop();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F8, false)) {
        play_session.step();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F9, false)) {
        compile_scripts();
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
        const bool changed = io.KeyShift ? undo.redo() : undo.undo();
        if (changed) {
            document.mark_dirty();
            selection.prune(scene.registry());
        }
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) {
        if (undo.redo()) {
            document.mark_dirty();
            selection.prune(scene.registry());
        }
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_N, false)) {
        request_new_scene();
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_O, false)) {
        request_open_scene();
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_I, false)) {
        request_import_dialog();
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
        if (io.KeyShift) {
            save_document_as();
        } else {
            (void)save_document();
        }
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && selection.active() != kInvalidEntity) {
        const Entity target = selection.active();
 // The opt-in guard refuses a protected root before the confirmation modal;
 // with the flag off this is the original unconditional request_delete().
        if (prefab_root_delete_guard_enabled() && !can_delete_entity(prefab_scene, target)) {
            context.status = "Prefab instance roots cannot be deleted; unpack the instance first";
        } else {
            request_delete(target);
        }
    }
}

void EditorApp::Impl::on_event(const platform::Event& event) {
    if (imgui != nullptr) {
        imgui->on_event(event);
    }
    if (event.type != platform::EventType::DropFile || event.dropped_file.empty()) {
        return;
    }
    std::filesystem::path path(std::string(event.dropped_file));
    if (import_open_) {
        import_queue_.push_back(path);
        context.status = "Queued " + path.filename().string() + " for import";
        return;
    }
    std::vector<std::filesystem::path> paths;
    paths.push_back(std::move(path));
    populate_import_dialog(std::move(paths));
}

void EditorApp::Impl::request_import_dialog() {
    if (file_dialog != nullptr && file_dialog->native()) {
        browse_import_sources(true);
        return;
    }
    populate_import_dialog({});
}

void EditorApp::Impl::populate_import_dialog(std::vector<std::filesystem::path> paths) {
    import_queue_ = std::move(paths);
    import_index_ = 0;
    import_options_ = ImportOptions{};
    import_conflict_ = ConflictPolicy::KeepBoth;
    std::snprintf(import_destination_, sizeof(import_destination_), "%s", "imported");
    import_error_.clear();
    import_preview_ = SourcePreview{};
    import_preview_key_.clear();
    if (import_queue_.empty()) {
        import_source_[0] = '\0';
        import_name_[0] = '\0';
    } else {
        import_queue_[0] = std::filesystem::path(import_queue_[0].lexically_normal());
        sync_import_fields();
    }
    import_open_next_frame_ = true;
}

void EditorApp::Impl::sync_import_fields() {
    if (import_index_ >= import_queue_.size()) {
        return;
    }
    const std::filesystem::path& source = import_queue_[import_index_];
    std::snprintf(import_source_, sizeof(import_source_), "%s", source.generic_string().c_str());
    const std::string stem = source.stem().string();
    std::snprintf(import_name_, sizeof(import_name_), "%s", stem.c_str());
    refresh_import_preview(true);
}

void EditorApp::Impl::refresh_import_preview(bool force) {
    const std::string key = import_source_;
    if (!force && key == import_preview_key_) {
        return;
    }
    import_preview_key_ = key;
    import_preview_ = SourcePreview{};
    if (key.empty()) {
        import_preview_.message = "Choose a source file or drop one into the editor.";
        return;
    }
    std::string error;
    import_preview_ = importer.preview_source(std::filesystem::path(key), &error);
    if (!import_preview_.valid) {
        import_preview_.message = error.empty() ? "Cannot preview this source." : error;
    }
}

void EditorApp::Impl::browse_import_sources(bool allow_multiple) {
    if (file_dialog == nullptr) {
        populate_import_dialog({});
        return;
    }
    FileDialogRequest request;
    request.title = allow_multiple ? "Import Assets" : "Import Asset";
    request.allow_multiple = allow_multiple;
    request.parent = window.native_handle();
    request.filters = {
        FileFilter{"Supported assets", "*.png;*.jpg;*.jpeg;*.tga;*.hdr;*.gltf;*.glb;*.mat"},
        FileFilter{"All files", "*.*"},
    };
    std::vector<std::filesystem::path> paths;
    std::string error;
    if (file_dialog->open_files(request, paths, &error)) {
        populate_import_dialog(std::move(paths));
        return;
    }
    if (!error.empty()) {
        populate_import_dialog({});
        import_error_ = error;
    }
}

void EditorApp::Impl::execute_import() {
    std::filesystem::path source =
        import_source_[0] != '\0'
            ? std::filesystem::path(import_source_)
            : (import_index_ < import_queue_.size() ? import_queue_[import_index_]
                                                    : std::filesystem::path{});
    if (source.empty()) {
        import_error_ = "Choose a source file first.";
        return;
    }
    ImportRequest request;
    request.source = source;
    request.destination = import_destination_;
    request.name = import_name_;
    request.options = import_options_;
    request.conflict = import_conflict_;

    ImportResult result;
    std::string error;
    if (!importer.import_file(request, result, &error)) {
        import_error_ = error.empty() ? "Import failed." : error;
        return;
    }
    assets.refresh();
    import_error_.clear();
    const std::string staged = result.staged_path.generic_string();
    WHALE_LOG_INFO("editor", "imported '{}' -> '{}' ({} bytes)", source.generic_string(), staged,
                 static_cast<unsigned long long>(result.meta.source_size));

    const bool from_queue = import_index_ < import_queue_.size();
    if (from_queue) {
        ++import_index_;
    }
    if (from_queue && import_index_ < import_queue_.size()) {
        context.status = "Imported " + result.meta.name;
        sync_import_fields();
        return;
    }
    context.status = "Imported " + result.meta.name;
    import_queue_.clear();
    import_index_ = 0;
    import_open_ = false;
    ImGui::CloseCurrentPopup();
}

void EditorApp::Impl::reimport_asset(const std::filesystem::path& asset_path) {
    std::filesystem::path meta = asset_path;
    meta += ".whalemeta";
    ImportResult result;
    std::string error;
    if (!importer.reimport_meta(meta, result, &error)) {
        show_error("Reimport failed", error.empty() ? "unknown error" : error);
        return;
    }
    assets.refresh();
    context.status = result.reimported ? "Reimported " + asset_path.filename().string()
                                       : "Already current: " + asset_path.filename().string();
}

void EditorApp::Impl::reimport_changed_assets() {
    std::vector<ImportResult> results;
    std::string error;
    const u32 count = importer.reimport_changed(&results, &error);
    assets.refresh();
    if (count == 0u && !error.empty()) {
        show_error("Reimport failed", error);
        return;
    }
    context.status = count == 0u ? "No imported assets changed"
                                 : std::format("Reimported {} asset(s)", count);
    WHALE_LOG_INFO("editor", "reimported {} asset(s)", count);
}

void EditorApp::Impl::refresh_missing_references() {

 // project root when a persisted reference is validated on codec load.

 // reachable host surface is this scan/recover chain plus AssetRecovery's
 // exposed helper; the reference's workspace-rename delegate is dropped, not faked.
    set_asset_reference_root(assets.root());
    missing_refs_ = scan_missing_references(scene, assets.root());
    recovery_paths_.clear();
    recovery_paths_.reserve(missing_refs_.size());
    for (const MissingReference& reference : missing_refs_) {
        std::array<char, 1024> buffer{};
        const std::string& path = reference.resolved_path.empty() ? reference.source_path
                                                                   : reference.resolved_path;
        std::snprintf(buffer.data(), buffer.size(), "%s", path.c_str());
        recovery_paths_.push_back(buffer);
    }
    if (!missing_refs_.empty()) {
        recovery_open_next_frame_ = true;
        context.status = std::format("{} missing asset reference(s)", missing_refs_.size());
        WHALE_LOG_WARN("editor", "{} missing asset reference(s) on load", missing_refs_.size());
    }
}

void EditorApp::Impl::apply_recovery(usize index, AssetRecoveryAction action,
                                     const std::filesystem::path& chosen) {
    if (index >= missing_refs_.size()) {
        return;
    }
    const MissingReference reference = missing_refs_[index];
    std::string error;
    if (!apply_asset_recovery(scene, reference.entity, action, chosen, assets.root(), &error)) {
        show_error("Asset recovery", error.empty() ? "could not record the resolution" : error);
        return;
    }
    document.mark_dirty();
    missing_refs_.erase(missing_refs_.begin() + static_cast<std::ptrdiff_t>(index));
    if (index < recovery_paths_.size()) {
        recovery_paths_.erase(recovery_paths_.begin() + static_cast<std::ptrdiff_t>(index));
    }
    context.status = action == AssetRecoveryAction::Ignore
                         ? "Ignored missing asset reference"
                         : "Resolved missing asset reference";
    WHALE_LOG_INFO("editor", "asset reference resolved on entity {} ({})", reference.entity,
                 action == AssetRecoveryAction::Ignore ? "ignored" : "located");
    if (missing_refs_.empty() && recovery_open_) {
        recovery_open_ = false;
        ImGui::CloseCurrentPopup();
    }
}

bool EditorApp::Impl::browse_recovery_file(usize index) {
    if (index >= missing_refs_.size()) {
        return false;
    }
    if (file_dialog == nullptr || !file_dialog->native()) {
        show_error("Locate unavailable",
                   "This platform has no native picker; type a path and press Replace.");
        return false;
    }
    FileDialogRequest request;
    request.title = "Locate Missing Asset";
    request.allow_multiple = false;
    request.parent = window.native_handle();
    request.filters = {FileFilter{"Assets", "*.gltf;*.glb;*.png;*.jpg;*.jpeg;*.mat;*.prefab"},
                       FileFilter{"All files", "*.*"}};
    std::vector<std::filesystem::path> paths;
    std::string error;
    if (!file_dialog->open_files(request, paths, &error)) {
        if (!error.empty()) {
            show_error("Locate failed", error);
        }
        return false;
    }
    if (paths.empty()) {
        return false;
    }
    apply_recovery(index, AssetRecoveryAction::Locate, paths.front());
    return true;
}

void EditorApp::Impl::draw_import_dialog() {
    if (import_open_next_frame_) {
        ImGui::OpenPopup("Import Asset");
        import_open_next_frame_ = false;
        import_open_ = true;
    }
    if (!ImGui::BeginPopupModal("Import Asset", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        import_open_ = false;
        return;
    }

    if (import_queue_.size() > 1) {
        ImGui::Text("Importing %zu selected file(s); file %zu of %zu.", import_queue_.size(),
                    import_index_ + 1, import_queue_.size());
    } else {
        ImGui::TextUnformatted("Import a source asset into the project.");
    }
    ImGui::TextDisabled("The staged copy and its .whalemeta sidecar land under assets/.");

    ImGui::Separator();
    ImGui::TextUnformatted("Source");
    ImGui::SetNextItemWidth(560.0f);
    if (ImGui::InputText("##import_source", import_source_, sizeof(import_source_))) {
        import_error_.clear();
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        refresh_import_preview(true);
    }
    ImGui::SameLine();
    if (ImGui::Button("Browse...")) {
        browse_import_sources(true);
    }

    if (import_preview_.valid) {
        const std::string kind = std::string(import_kind_name(import_preview_.kind));
        ImGui::TextDisabled("%s  |  %s", kind.c_str(), import_preview_.message.c_str());
    } else if (!import_preview_.message.empty()) {
        ImGui::TextColored(ImVec4(0.92f, 0.55f, 0.45f, 1.0f), "%s", import_preview_.message.c_str());
    }

    ImGui::TextUnformatted("Destination (relative to the asset root)");
    ImGui::SetNextItemWidth(300.0f);
    ImGui::InputText("##import_destination", import_destination_, sizeof(import_destination_));
    ImGui::SameLine();
    ImGui::TextUnformatted("Name");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(180.0f);
    ImGui::InputText("##import_name", import_name_, sizeof(import_name_));

    if (import_preview_.kind == ImportKind::Texture) {
        if (ImGui::CollapsingHeader("Texture options", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::Checkbox("sRGB", &import_options_.texture.srgb);
            ImGui::SameLine();
            ImGui::Checkbox("Normal map", &import_options_.texture.normal_map);
            ImGui::SetNextItemWidth(140.0f);
            constexpr const char* kFormats[] = {"Auto", "RGBA8", "BC7", "BC5", "ASTC 4x4"};
            int format = static_cast<int>(import_options_.texture.format);
            if (ImGui::Combo("Format", &format, kFormats, 5)) {
                import_options_.texture.format = static_cast<TextureFormat>(format);
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(120.0f);
            int mips = static_cast<int>(import_options_.texture.mips);
            if (ImGui::DragInt("Max mips", &mips, 1.0f, 0, 16)) {
                import_options_.texture.mips = static_cast<u32>(std::clamp(mips, 0, 16));
            }
        }
    } else if (import_preview_.kind == ImportKind::Mesh) {
        if (ImGui::CollapsingHeader("Mesh options", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::SetNextItemWidth(150.0f);
            ImGui::DragFloat("Scale", &import_options_.mesh.scale, 0.01f, 0.001f, 100.0f, "%.3f");
            ImGui::SameLine();
            constexpr const char* kAxes[] = {"Y up", "Z up"};
            int axis = static_cast<int>(import_options_.mesh.up_axis);
            ImGui::SetNextItemWidth(110.0f);
            if (ImGui::Combo("Up axis", &axis, kAxes, 2)) {
                import_options_.mesh.up_axis = static_cast<MeshUpAxis>(axis);
            }
            ImGui::Checkbox("Import normals", &import_options_.mesh.import_normals);
            ImGui::SameLine();
            ImGui::Checkbox("Import tangents", &import_options_.mesh.import_tangents);
        }
    } else {
        ImGui::TextDisabled("Import a PNG/JPEG/TGA/HDR or a glTF to see type-specific options.");
    }

    if (ImGui::CollapsingHeader("Material defaults")) {
        ImGui::ColorEdit4("Base color", &import_options_.material.base_color.x,
                          ImGuiColorEditFlags_Float | ImGuiColorEditFlags_DisplayRGB);
        ImGui::SetNextItemWidth(140.0f);
        ImGui::DragFloat("Metallic", &import_options_.material.metallic, 0.01f, 0.0f, 1.0f);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(140.0f);
        ImGui::DragFloat("Roughness", &import_options_.material.roughness, 0.01f, 0.0f, 1.0f);
    }

    constexpr const char* kConflicts[] = {"Replace", "Keep both", "Fail"};
    int conflict = static_cast<int>(import_conflict_);
    ImGui::SetNextItemWidth(150.0f);
    if (ImGui::Combo("On conflict", &conflict, kConflicts, 3)) {
        import_conflict_ = static_cast<ConflictPolicy>(conflict);
    }

    if (!import_error_.empty()) {
        ImGui::PushTextWrapPos(560.0f);
        ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.40f, 1.0f), "%s", import_error_.c_str());
        ImGui::PopTextWrapPos();
    }

    ImGui::Separator();
    if (ImGui::Button("Import", ImVec2(120.0f, 0.0f))) {
        execute_import();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(120.0f, 0.0f))) {
        import_queue_.clear();
        import_index_ = 0;
        import_open_ = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void EditorApp::Impl::draw_recovery_dialog() {
    if (recovery_open_next_frame_) {
        ImGui::OpenPopup("Missing Assets");
        recovery_open_next_frame_ = false;
        recovery_open_ = true;
    }
    if (!ImGui::BeginPopupModal("Missing Assets", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        recovery_open_ = false;
        return;
    }

    ImGui::Text("%zu asset reference(s) could not be found.", missing_refs_.size());
    ImGui::TextDisabled("Locate or replace each file; the resolution is written into the scene.");
    ImGui::Separator();

    for (usize index = 0; index < missing_refs_.size(); ++index) {
        if (index >= recovery_paths_.size()) {
            break;
        }
        const MissingReference& reference = missing_refs_[index];
        ImGui::PushID(static_cast<int>(index));
        ImGui::Text("Entity %u", reference.entity);
        ImGui::SameLine();
        ImGui::TextDisabled("%s", reference.source_path.c_str());
        ImGui::SetNextItemWidth(430.0f);
        ImGui::InputText("##recovery_path", recovery_paths_[index].data(),
                         recovery_paths_[index].size());
        ImGui::SameLine();
        if (ImGui::Button("Locate...")) {
            if (browse_recovery_file(index)) {
                ImGui::PopID();
                break;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Replace")) {
            apply_recovery(index, AssetRecoveryAction::Replace,
                           std::filesystem::path(recovery_paths_[index].data()));
            ImGui::PopID();
            break;
        }
        ImGui::SameLine();
        if (ImGui::Button("Ignore")) {
            apply_recovery(index, AssetRecoveryAction::Ignore, {});
            ImGui::PopID();
            break;
        }
        ImGui::PopID();
    }

    if (missing_refs_.empty()) {
        ImGui::TextDisabled("All references resolved.");
    }
    ImGui::Separator();
    if (ImGui::Button("Close", ImVec2(110.0f, 0.0f))) {
        recovery_open_ = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}


} // namespace whale::editor
