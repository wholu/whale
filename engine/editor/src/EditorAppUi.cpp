// EditorAppUi.cpp - The ImGui menu bar, dockspace, orientation overlay and dialogs.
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

namespace {

void draw_editor_menu_bar(EditorApp::Impl& app, bool& about_open) {
    // Publish the live ledger so automation's guarded delete can consult the same
    // veto without a new AutomationBindings field. Inert while the opt-in is off.
    set_prefab_root_delete_guard(prefab_root_delete_guard_enabled(), &app.prefab_scene);
    if (!ImGui::BeginMenuBar()) {
        return;
    }
    if (ImGui::BeginMenu("File")) {
        if (ImGui::MenuItem("New Scene", "Ctrl+N")) {
            app.request_new_scene();
        }
        if (ImGui::MenuItem("Open Scene...", "Ctrl+O")) {
            app.request_open_scene();
        }
        if (ImGui::MenuItem("Import Asset...", "Ctrl+I")) {
            app.request_import_dialog();
        }
        if (ImGui::MenuItem("Reimport Changed")) {
            app.reimport_changed_assets();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Save", "Ctrl+S")) {
            (void)app.save_document();
        }
        if (ImGui::MenuItem("Save As...", "Ctrl+Shift+S")) {
            app.save_document_as();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Exit", "Alt+F4")) {
            app.request_quit();
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit")) {
        const std::string undo_label = app.undo.can_undo()
                                           ? "Undo " + std::string(app.undo.undo_name())
                                           : std::string("Undo");
        const std::string redo_label = app.undo.can_redo()
                                           ? "Redo " + std::string(app.undo.redo_name())
                                           : std::string("Redo");
        if (ImGui::MenuItem(undo_label.c_str(), "Ctrl+Z", false, app.undo.can_undo())) {
            (void)app.undo.undo();
        }
        if (ImGui::MenuItem(redo_label.c_str(), "Ctrl+Y", false, app.undo.can_redo())) {
            (void)app.undo.redo();
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Delete Selected", "Del",
                            false, app.selection.active() != kInvalidEntity)) {
            app.request_delete(app.selection.active());
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Prefab")) {
        const Entity active = app.selection.active();
        if (ImGui::MenuItem("Create From Selection", nullptr, false,
                            active != kInvalidEntity && app.scene.registry().valid(active))) {
            app.create_prefab_from_selection();
        }
        if (ImGui::MenuItem("Unpack Selected Instance", nullptr, false,
                            app.prefab_scene.is_instance_root(active))) {
            app.unpack_prefab(active);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Refresh All Instances", nullptr, false,
                            !app.prefab_scene.instances().empty())) {
            app.refresh_prefabs();
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Window")) {
        ImGui::MenuItem(hierarchy_panel_name(), nullptr, &app.panel_state.hierarchy);
        ImGui::MenuItem(inspector_panel_name(), nullptr, &app.panel_state.inspector);
        ImGui::MenuItem(viewport_panel_name(), nullptr, &app.panel_state.viewport);
        ImGui::MenuItem(asset_panel_name(), nullptr, &app.panel_state.assets);
        ImGui::MenuItem(console_panel_name(), nullptr, &app.panel_state.console);
        ImGui::MenuItem(stats_panel_name(), nullptr, &app.panel_state.stats);
        ImGui::MenuItem(anim_graph_panel_name(), nullptr, &app.panel_state.anim_graph);
        ImGui::MenuItem(sequencer_panel_name(), nullptr, &app.panel_state.sequencer);
        ImGui::MenuItem(property_matrix_panel_name(), nullptr, &app.panel_state.matrix);
        ImGui::MenuItem(landscape_panel_name(), nullptr, &app.panel_state.landscape);
        ImGui::MenuItem(sprout_panel_name(), nullptr, &app.panel_state.sprout);
        ImGui::MenuItem(material_panel_name(), nullptr, &app.panel_state.material);
        ImGui::MenuItem(mosaic_panel_name(), nullptr, &app.panel_state.mosaic);
        ImGui::Separator();
        if (ImGui::MenuItem("Reset Layout")) {
            app.reset_layout = true;
            app.panel_state = PanelState{};
            app.context.status = "Layout reset";
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Play")) {
        PlaySession* session = app.play.session;
        if (ImGui::MenuItem("Play / Resume", "F5", false, session != nullptr && !session->playing())) {
            app.start_play();
        }
        if (ImGui::MenuItem("Pause", "F6", false, session != nullptr && session->playing())) {
            session->pause();
        }
        if (ImGui::MenuItem("Step", "F8", false, session != nullptr)) {
            session->step();
        }
        if (ImGui::MenuItem("Stop", "F7", false, session != nullptr && session->active())) {
            session->stop();
        }
        ImGui::Separator();
        if (session == nullptr) {
            ImGui::TextDisabled("No play session bound");
        } else {
            const char* status = session->playing() ? "Playing"
                                 : (session->paused() ? "Paused" : "Stopped");
            ImGui::TextDisabled("%s  %.2fs  x%.2f", status, static_cast<f64>(session->play_time()),
                                static_cast<f64>(session->time_scale()));
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Tools")) {
        if (ImGui::BeginMenu("Landscape")) {
            if (ImGui::MenuItem("Create 1 km Landscape")) {
                app.create_landscape_entity();
            }
            bool editing = app.landscape.editing();
            if (ImGui::MenuItem("Edit Mode", nullptr, &editing)) {
                app.landscape.set_editing(editing);
            }
            const LandscapeComponent* terrain =
                app.scene.registry().try_get<LandscapeComponent>(app.landscape.target());
            const bool has_terrain = terrain != nullptr && terrain->valid();
            if (ImGui::MenuItem("Fill 10k Foliage", nullptr, false, has_terrain)) {
                app.landscape.fill_foliage_type(app.landscape.brush().foliage_type, 10000);
            }
            if (ImGui::MenuItem("Demo Landscape")) {
                app.create_demo_landscape();
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Material")) {
            if (ImGui::MenuItem("New Material")) {
                app.material_editor.new_material("New Material", app.context.time_seconds);
            }
            if (ImGui::MenuItem("Author Toon Material")) {
                app.material_editor.author_toon_material("Toon Material", app.context.time_seconds);
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Compile")) {
                app.material_editor.request_compile(app.context.time_seconds, true);
            }
            if (ImGui::MenuItem("Save", "Ctrl+Shift+S")) {
                app.save_material_to_default();
            }
            ImGui::Separator();
            ImGui::MenuItem(material_panel_name(), nullptr, &app.panel_state.material);
            ImGui::EndMenu();
        }
        ImGui::EndMenu();
    }
#if defined(WHALE_EDITOR_LIVE_CODING)
    if (app.live_coding != nullptr && ImGui::BeginMenu("Scripts")) {
        const std::string status = app.live_coding->status_line();
        ImGui::TextDisabled("%s", status.c_str());
        ImGui::Separator();
        if (ImGui::MenuItem("Compile and Reload", "F9")) {
            app.compile_scripts();
        }
        const bool can_restart = app.live_coding->restart_plan().valid();
        if (ImGui::MenuItem("Hot Restart (Native)", nullptr, false, can_restart)) {
            app.restart_editor();
        }
        if (!can_restart) {
            ImGui::TextDisabled("No restart command line");
        }
        ImGui::EndMenu();
    }
#endif
    if (ImGui::BeginMenu("Help")) {
        if (ImGui::MenuItem("About whale_editor")) {
            about_open = true;
        }
        ImGui::EndMenu();
    }

    // Right aligned frame/selection status.
    const std::string status =
        std::format("{} entities  {} selected  {:.2f} ms", app.stats.entities,
                    app.selection.size(), static_cast<f64>(app.stats.cpu_ms));
    const f32 width = ImGui::CalcTextSize(status.c_str()).x;
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() - width - 16.0f));
    ImGui::TextDisabled("%s", status.c_str());
    ImGui::EndMenuBar();
}

} // namespace

// EditorAppRun.cpp drives this overlay from the frame loop; the declaration lives in
// EditorAppSupport.h, so the definition keeps external linkage instead of the anonymous
// namespace the other UI helpers use.
void draw_orientation_overlay() {
    // Screen-space cross-check: these markers use the same ImGui projection and the same
    // composite as the rest of the UI. If the frame is mirrored, TOP-LEFT appears at the
    // bottom-right and the L outline is at the wrong corner.
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImDrawList* draw_list = ImGui::GetForegroundDrawList();
    const ImVec2 origin = viewport->Pos;
    const ImVec2 size = viewport->Size;
    const ImU32 red = IM_COL32(255, 70, 70, 255);
    const ImU32 green = IM_COL32(90, 230, 120, 255);
    const ImU32 blue = IM_COL32(90, 150, 255, 255);
    const ImU32 yellow = IM_COL32(255, 220, 80, 255);

    draw_list->AddLine(ImVec2(origin.x, origin.y), ImVec2(origin.x + 200.0f, origin.y), red, 5.0f);
    draw_list->AddLine(ImVec2(origin.x, origin.y), ImVec2(origin.x, origin.y + 90.0f), red, 5.0f);
    draw_list->AddText(ImVec2(origin.x + 10.0f, origin.y + 10.0f), yellow, "TOP-LEFT");
    draw_list->AddText(ImVec2(origin.x + size.x - 130.0f, origin.y + 10.0f), green, "TOP-RIGHT");
    draw_list->AddText(ImVec2(origin.x + 10.0f, origin.y + size.y - 26.0f), blue, "BOTTOM-LEFT");
    // Upward arrow at the top edge; a mirrored composite points it down.
    const ImVec2 arrow{origin.x + size.x * 0.5f, origin.y + 34.0f};
    draw_list->AddTriangleFilled(ImVec2(arrow.x, arrow.y - 18.0f), ImVec2(arrow.x - 16.0f, arrow.y + 8.0f),
                                 ImVec2(arrow.x + 16.0f, arrow.y + 8.0f), yellow);
}

namespace {

void draw_dialogs(EditorApp::Impl& app) {
    if (app.popup_to_open_ != nullptr) {
        ImGui::OpenPopup(app.popup_to_open_);
        app.popup_to_open_ = nullptr;
    }

    if (ImGui::BeginPopupModal("Unsaved Changes", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const std::string name = app.document.path().empty()
                                     ? std::string("Untitled")
                                     : app.document.path().filename().string();
        ImGui::Text("Save changes to \"%s\"?", name.c_str());
        ImGui::TextDisabled("Unsaved edits are lost if you discard them.");
        ImGui::Separator();
        if (ImGui::Button("Save", ImVec2(110.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
            app.handle_unsaved_choice(UnsavedChoice::Save);
        }
        ImGui::SameLine();
        if (ImGui::Button("Discard", ImVec2(110.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
            app.handle_unsaved_choice(UnsavedChoice::Discard);
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
            app.handle_unsaved_choice(UnsavedChoice::Cancel);
        }
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopupModal("Open Scene", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Scene path (.whalescene)");
        ImGui::SetNextItemWidth(520.0f);
        ImGui::InputText("##open_path", app.path_buffer_, sizeof(app.path_buffer_));
        ImGui::Separator();
        if (ImGui::Button("Open", ImVec2(110.0f, 0.0f))) {
            // Replacing the document invalidates the PIE snapshot; stop play before the
            // scene is cleared by a successful load, after the unsaved prompt resolved.
            app.play_session.stop();
            std::string error;
            if (app.document.open(app.path_buffer_, &error)) {
                app.sequencer.reset();
                app.editor_scene.sync();
                app.selection.clear();
                app.undo.clear();
                app.history.cancel();
                app.landscape.set_target(kInvalidEntity);
                app.landscape.set_editing(false);
                for (Entity entity : app.scene.registry().entities()) {
                    if (app.scene.registry().try_get<LandscapeComponent>(entity) != nullptr) {
                        app.landscape.set_target(entity);
                        break;
                    }
                }
                app.context.status = "Opened " + app.document.path().filename().string();
                app.refresh_missing_references();
                ImGui::CloseCurrentPopup();
            } else {
                app.show_error("Open failed", error);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopupModal("Save Scene As", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Scene path (.whalescene)");
        ImGui::SetNextItemWidth(520.0f);
        ImGui::InputText("##save_path", app.path_buffer_, sizeof(app.path_buffer_));
        ImGui::Separator();
        if (ImGui::Button("Save", ImVec2(110.0f, 0.0f))) {
            if (app.play_session.active()) {
                app.play_session.stop();
                if (app.automation != nullptr) {
                    app.automation->note_external_edit();
                }
            }
            std::string error;
            if (app.document.save_as(app.path_buffer_, &error)) {
                app.context.status = "Saved " + app.document.path().filename().string();
                const UnsavedAction action = app.after_save_as_action_;
                app.after_save_as_action_ = UnsavedAction::None;
                ImGui::CloseCurrentPopup();
                if (action != UnsavedAction::None) {
                    app.execute_unsaved_action(action);
                }
            } else {
                app.show_error("Save failed", error);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(110.0f, 0.0f))) {
            app.after_save_as_action_ = UnsavedAction::None;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopupModal("Delete Entity", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const Entity entity = app.delete_target_;
        if (!app.scene.registry().valid(entity)) {
            app.delete_target_ = kInvalidEntity;
            app.delete_dialog_open_ = false;
            ImGui::CloseCurrentPopup();
        } else {
            const std::vector<Entity> subtree = collect_subtree(app.scene, entity);
            const NameComponent* name = app.scene.registry().try_get<NameComponent>(entity);
            const char* label = name != nullptr && !name->name.empty() ? name->name.c_str() : "<unnamed>";
            if (subtree.size() > 1u) {
                ImGui::Text("Delete \"%s\" and its %zu descendant(s)?", label, subtree.size() - 1u);
            } else {
                ImGui::Text("Delete \"%s\"?", label);
            }
            ImGui::TextDisabled("Children are deleted too; no child is promoted to a root.");
            ImGui::Separator();
            if (ImGui::Button("Delete", ImVec2(110.0f, 0.0f))) {
                if (prefab_root_delete_guard_enabled()) {
                    DeleteGuardOptions options;
                    options.protect_prefab_roots = true;
                    options.prefabs = &app.prefab_scene;
                    const std::function<bool(Entity)> can_delete =
                        [scene = &app.prefab_scene](Entity candidate) {
                            return can_delete_entity(*scene, candidate);
                        };
                    app.history.begin("Delete Entity");
                    const usize removed = delete_subtree(app.scene, entity, can_delete, options);
                    if (removed != 0u) {
                        (void)app.history.commit();
                        app.editor_scene.sync();
                        app.selection.prune(app.scene.registry());
                        app.document.mark_dirty();
                        app.context.status = "Deleted " + std::string(label);
                    } else {
                        // An all-refused batch changes nothing: no commit, no dirty, no status.
                        app.history.cancel();
                    }
                } else {
                    app.history.begin("Delete Entity");
                    (void)delete_subtree(app.scene, entity);
                    (void)app.history.commit();
                    app.editor_scene.sync();
                    app.selection.prune(app.scene.registry());
                    app.document.mark_dirty();
                    app.context.status = "Deleted " + std::string(label);
                }
                app.delete_target_ = kInvalidEntity;
                app.delete_dialog_open_ = false;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(110.0f, 0.0f))) {
                app.delete_target_ = kInvalidEntity;
                app.delete_dialog_open_ = false;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopupModal("Scene Error", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::PushTextWrapPos(520.0f);
        ImGui::TextUnformatted(app.dialog_error_.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Separator();
        if (ImGui::Button("Close", ImVec2(110.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    app.draw_import_dialog();
    app.draw_recovery_dialog();
}

} // namespace

// Also called from EditorAppRun.cpp (EditorAppSupport.h declares it), so the dockspace keeps
// external linkage too; the anonymous helpers above stay reachable for the rest of this unit.
void draw_dockspace(EditorApp::Impl& app) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
                             ImGuiWindowFlags_MenuBar;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::Begin("##WhaleDockHost", nullptr, flags);
    ImGui::PopStyleVar(3);

    // Member, not a function-local static: the flag belongs to this editor instance and
    // must not leak across hosts (tests build more than one Impl per process).
    draw_editor_menu_bar(app, app.about_open_);

    const ImVec2 available = ImGui::GetContentRegionAvail();
    const ImGuiID dockspace_id = ImGui::GetID(kDockspaceName);
    ImGui::DockSpace(dockspace_id, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_PassthruCentralNode);
    ImGuiDockNode* dockspace_node = ImGui::DockBuilderGetNode(dockspace_id);
    const bool layout_missing =
        dockspace_node == nullptr || (dockspace_node->IsLeafNode() && dockspace_node->Windows.Size == 0);
    if (app.reset_layout || layout_missing) {
        (void)build_default_layout(dockspace_id, available);
        app.reset_layout = false;
        app.layout_built = true;
        WHALE_LOG_INFO("editor", "default dockspace layout built");
    }

    if (app.about_open_) {
        ImGui::OpenPopup("About whale_editor");
        app.about_open_ = false;
    }
    if (ImGui::BeginPopupModal("About whale_editor", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("whale editor shell (M12.1)");
        ImGui::Separator();
        ImGui::TextDisabled("Dear ImGui %s (docking), Vulkan 1.2, SDL3", IMGUI_VERSION);
        ImGui::TextDisabled("M13: translate/rotate/scale gizmos, picking, play-in-editor.");
        if (ImGui::Button("Close")) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    draw_dialogs(app);
    ImGui::End();
}

} // namespace whale::editor
