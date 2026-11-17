#pragma once

// The editor application implementation, split out of
// engine/editor/src/EditorApp.cpp by the module-layout split lane.
//
// `struct EditorApp::Impl` is the object every other unit's members belong
// to, so the type moved here with its small members; the definitions
// elsewhere are members of it and include this header.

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
// Bridges the three helpers the split lane left in per-unit anonymous namespaces.
#include "EditorAppSupport.h"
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

// Included inside the includer's `namespace whale::editor {` (EditorApp.cpp, EditorAppRun.cpp,
// EditorAppDialogs.cpp and EditorAppUi.cpp all wrap it). A namespace-name cannot be re-opened
// nested inside itself here: defining `EditorApp::Impl` then fails with "namespace 'editor' does
// not enclose namespace 'EditorApp'". This header therefore must not open or close any namespace;
// the includer owns the enclosing scope.

struct EditorApp::Impl final : platform::EventSink {
    EditorOptions options;

    platform::Window window;
    rhi::Device device;
    Scene scene;
    Selection selection;
    UndoStack undo;
    Sequencer sequencer;
    SceneDocument document;
    PrefabLibrary prefab_library;
    PrefabScene prefab_scene;
    SceneSnapshotHistory history;
    UnsavedPrompt unsaved;
    // E6: terrain sculpt/paint/foliage session and its stroke undo.
    LandscapeEditor landscape;
    AssetDatabase assets;
    renderer::Camera camera;
    PlayState play;
    PlaySession play_session;
    BlueprintSession blueprint;
    // E6: bake/preview/tuning model for the MM panel. Headless hosts and tests
    // construct the session directly; the app wires it into the context only
    // when --mm-debug or --mm-db is set.
    MotionEditorSession motion;
#if defined(WHALE_EDITOR_LIVE_CODING)
    // Declared after play_session so its destructor (and ALC release) runs
    // while the play world is still alive.
    std::unique_ptr<EditorLiveCoding> live_coding;
#endif
    PanelState panel_state;
    FrameStats stats;

    // E3: graph document, undo snapshots, and the debounced compile scheduler. The panel
    // renders this state; the app owns it so compilation continues when the tab is hidden.
    MaterialEditorState material_editor;
    // F1: procedural graph authoring model. The ImGui panel renders it.
    whale::sprout::EditorSession sprout_session;
    // Mosaic cell streaming session shown in the Mosaic panel. Null unless
    // --mosaic was passed.
    std::unique_ptr<MosaicView> mosaic_view;

    // E1: import pipeline, native picker, thumbnail cache, and content-browser state.
    std::unique_ptr<IFileDialogService> file_dialog;
    ImportPipeline importer;
    ThumbnailCache thumbnails;
    ContentBrowserState browser;
    std::vector<MissingReference> missing_refs_;
    std::vector<std::array<char, 1024>> recovery_paths_;

    std::vector<std::filesystem::path> import_queue_;
    usize import_index_ = 0;
    ImportOptions import_options_;
    ConflictPolicy import_conflict_ = ConflictPolicy::KeepBoth;
    SourcePreview import_preview_;
    std::string import_error_;
    std::string import_preview_key_;
    bool import_open_ = false;
    bool import_open_next_frame_ = false;
    bool recovery_open_next_frame_ = false;
    bool recovery_open_ = false;
    char import_source_[1024] = {};
    char import_destination_[256] = "imported";
    char import_name_[256] = {};

    std::unique_ptr<ui::ImGuiLayer> imgui;
    ui::UiRenderer ui_renderer;
    EditorScene editor_scene;
    ViewportRenderer viewport;
    std::vector<std::unique_ptr<Panel>> panels;

    bool quit = false;
    bool reset_layout = false;
    // Set when build_default_layout() ran this frame so the viewport becomes the
    // active center tab after the panels create their windows. Persisted ini tab
    // choices are left alone on later launches.
    bool layout_built = false;

    // Dialog state. Popups are opened from draw_dialogs() so they are owned by the
    // dockspace window, not by a transient menu window.
    bool about_open_ = false;
    const char* popup_to_open_ = nullptr;
    bool delete_dialog_open_ = false;
    Entity delete_target_ = kInvalidEntity;
    UnsavedAction after_save_as_action_ = UnsavedAction::None;
    char path_buffer_[1024] = {};
    std::string dialog_error_;
    f32 last_ui_scale_ = -1.0f;
    std::string last_window_title_;

    EditorContext context;

    ImTextureID viewport_texture = 0;
    rhi::Texture* viewport_texture_ptr = nullptr;

    std::unique_ptr<rhi::Buffer> capture_buffer;
    bool capture_recorded = false;

    // Live automation attachment. The session borrows the editor's scene,
    // document, undo stack, selection, and PlaySession; the server only queues
    // request lines, so pump() runs here on the frame thread.
    std::unique_ptr<automation::AutomationSession> automation;
    std::unique_ptr<automation::AutomationServer> automation_server;
    std::filesystem::path automation_capture_path;
    std::unique_ptr<rhi::Buffer> automation_capture_buffer;
    rhi::ReadbackTicket automation_capture_ticket;
    bool automation_capture_pending = false;
    bool automation_capture_recorded = false;

    Impl()
        : sequencer(scene, undo),
          document(scene),
          prefab_scene(scene, &prefab_library),
          history(document, undo),
          landscape(scene, undo, document),
          play_session(scene, play),
          imgui(std::make_unique<ui::ImGuiLayer>()),
          context{scene, selection, undo, document, history, unsaved, assets, camera, *imgui,
                  viewport, editor_scene, stats, panel_state, play, quit, reset_layout, 0, 1, 1,
                  false, false, 0, 0.0, std::string{}, {}, {}, {}, {}, {}, nullptr, nullptr, {},
                  // request_reimport, then the services wired below: sequencer, landscape,
                  // blueprint, prefabs, the four prefab requests, material, sprout.
                  {}, nullptr, nullptr, nullptr, nullptr, {}, {}, {}, {}, nullptr, &sprout_session} {
        context.viewport_texture = 0;
        context.command = [this](const std::string& line) { run_command(line); };
        context.set_mouse_capture = [this](bool enabled) { window.set_mouse_capture(enabled); };
        context.mouse_captured = [this]() { return window.mouse_captured(); };
        context.mouse_delta = [this](f32& delta_x, f32& delta_y) {
            window.mouse_delta(delta_x, delta_y);
        };
        context.request_delete = [this](Entity entity) { request_delete(entity); };
        // PIE uses the same sequence evaluation as editor playback, but binds the cloned
        // world by name because the clone allocates fresh entity ids.
        play_session.tick = [this](Scene& play_scene, f32 delta) {
            if (!sequencer.pie_active()) {
                sequencer.begin_pie(play_scene);
            }
            sequencer.update_pie(delta);
        };

        SceneComponentCodec editor_material;
        editor_material.name = "EditorMaterialComponent";
        editor_material.version = 1;
        editor_material.save = [this](Entity entity, std::vector<u8>& payload) {
            const EditorMaterialComponent* material =
                scene.registry().try_get<EditorMaterialComponent>(entity);
            if (material == nullptr) {
                return false;
            }
            payload.resize(sizeof(*material));
            std::memcpy(payload.data(), material, sizeof(*material));
            return true;
        };
        editor_material.load = [this](Entity entity, std::span<const u8> payload) {
            if (payload.size() != sizeof(EditorMaterialComponent) ||
                !scene.registry().valid(entity)) {
                return false;
            }
            EditorMaterialComponent& material =
                scene.registry().emplace_or_replace<EditorMaterialComponent>(entity);
            std::memcpy(&material, payload.data(), payload.size());
            return true;
        };
        document.set_external_components({std::move(editor_material),
                                          make_landscape_codec(scene),
                                          make_editor_asset_ref_codec(scene)});
        context.landscape = &landscape;

        prefab_scene.register_document(document);
        prefab_scene.set_selection(&selection);
        context.prefabs = &prefab_scene;
        context.request_create_prefab = [this]() { create_prefab_from_selection(); };
        context.request_instantiate_prefab = [this](const std::filesystem::path& path) {
            instantiate_prefab(path);
        };
        context.request_unpack_prefab = [this](Entity entity) { unpack_prefab(entity); };
        context.request_refresh_prefabs = [this]() { refresh_prefabs(); };
        context.thumbnails = &thumbnails;
        context.browser = &browser;
        context.sequencer = &sequencer;
        context.request_import = [this]() { request_import_dialog(); };
        context.request_reimport = [this](const std::filesystem::path& path) { reimport_asset(path); };
        context.blueprint = &blueprint;
        context.material = &material_editor;
        material_editor.start_worker();
        file_dialog = make_native_file_dialog_service();
    }

    void refresh_viewport_texture() {
        rhi::Texture* current = viewport.texture();
        if (current == viewport_texture_ptr) {
            return;
        }
        if (viewport_texture != 0) {
            imgui->remove_texture(viewport_texture);
            viewport_texture = 0;
        }
        viewport_texture_ptr = current;
        if (current != nullptr) {
            viewport_texture = imgui->add_texture(*current);
        }
        context.viewport_texture = viewport_texture;
    }

    void start_automation() {
        if (!options.automation_requested) {
            return;
        }
        automation::AutomationConfig config;
        config.project_root = options.automation_project.empty()
                                  ? std::filesystem::current_path()
                                  : options.automation_project;
        config.token = options.automation_token;
        config.allow_writes = options.automation_writes;

        automation::AutomationBindings bindings;
        bindings.scene = &scene;
        bindings.document = &document;
        bindings.undo = &undo;
        bindings.selection = &selection;
        bindings.play = &play_session;
        bindings.capture = [this](const std::filesystem::path& path,
                                  automation::CaptureCompletion& completion,
                                  std::string& error) {
            if (automation_capture_pending) {
                error = "the previous viewport capture has not rendered yet";
                return automation::CaptureDisposition::Failed;
            }
            automation_capture_path = path;
            automation_capture_pending = true;
            automation_capture_recorded = false;
            automation_capture_ticket = {};
            automation_capture_buffer.reset();
            completion = {};
            return automation::CaptureDisposition::Queued;
        };

        automation = std::make_unique<automation::AutomationSession>(std::move(config),
                                                                     std::move(bindings));
        automation::ServerOptions server_options;
        server_options.port = static_cast<u16>(options.automation_port);
        automation_server = std::make_unique<automation::AutomationServer>(*automation, server_options);
        std::string error;
        if (!automation_server->start(&error)) {
            WHALE_LOG_ERROR("editor.automation", "cannot start the endpoint: {}", error);
            automation_server.reset();
            automation.reset();
            return;
        }
        std::printf("{\"event\":\"automation-ready\",\"port\":%u,\"project\":\"%s\",\"write\":%s}\n",
                    static_cast<unsigned>(automation_server->port()),
                    automation->config().project_root.generic_string().c_str(),
                    options.automation_writes ? "true" : "false");
        std::fflush(stdout);
        WHALE_LOG_INFO("editor.automation", "live endpoint on 127.0.0.1:{} (write {})",
                     automation_server->port(), options.automation_writes);
    }

    // Called once per frame after every panel and shortcut has run. The undo
    // generation is the single human-edit boundary: any record/undo/redo/clear
    // bumps it, and the automation revision follows with one conflict marker.
    void sync_automation_external_edits() {
        if (automation != nullptr) {
            (void)automation->sync_external_edits();
        }
    }

    // A queued capture must not stay pending when the frame that would complete it
    // is skipped (minimized window, failed begin_frame). Report failure so the
    // client can retry instead of polling forever. Never destroy the staging
    // buffer while its copy may still be in flight.
    void fail_pending_automation_capture(rhi::Device& device, const char* reason) {
        if (!automation_capture_pending) {
            return;
        }
        if (automation_capture_recorded) {
            // Bounded first; the full idle is the safety net before freeing a
            // buffer the GPU might still write. This is an abandonment path, so
            // a device-wide wait is acceptable here.
            (void)device.wait_readback(automation_capture_ticket);
            device.wait_idle();
        }
        automation_capture_pending = false;
        automation_capture_recorded = false;
        automation_capture_ticket = {};
        automation_capture_buffer.reset();
        if (automation != nullptr) {
            automation->note_capture_failed(automation_capture_path, reason);
        }
    }

    void finish_automation_capture(rhi::Device& device) {
        if (!automation_capture_pending || automation == nullptr) {
            automation_capture_pending = false;
            automation_capture_buffer.reset();
            return;
        }
        automation_capture_pending = false;
        const rhi::Texture* texture = viewport.texture();
        if (texture == nullptr || !automation_capture_recorded || !automation_capture_buffer) {
            automation->note_capture_failed(automation_capture_path,
                                            "the viewport texture is not readable");
            automation_capture_buffer.reset();
            return;
        }
        const u32 width = viewport.width();
        const u32 height = viewport.height();
        const u64 size = static_cast<u64>(width) * height * 4u;
        std::vector<u8> pixels(static_cast<usize>(size));
        // Waits only for the frame that recorded the copy; no device-wide idle.
        if (!device.read_buffer(*automation_capture_buffer, automation_capture_ticket,
                                pixels.data(), size)) {
            automation->note_capture_failed(automation_capture_path,
                                            "the capture readback did not complete");
            automation_capture_buffer.reset();
            return;
        }
        std::error_code directory_error;
        if (!automation_capture_path.parent_path().empty()) {
            std::filesystem::create_directories(automation_capture_path.parent_path(),
                                                directory_error);
        }
        // The offscreen viewport is RGBA8 and already top-down, so no channel
        // swap or vertical flip is needed here.
        if (!write_capture_png(automation_capture_path, pixels, width, height, false)) {
            automation->note_capture_failed(automation_capture_path,
                                            "failed to encode the viewport PNG");
            automation_capture_buffer.reset();
            return;
        }
        std::error_code size_error;
        const u64 bytes = static_cast<u64>(
            std::filesystem::file_size(automation_capture_path, size_error));
        automation->note_capture_complete(automation_capture_path, width, height,
                                          size_error ? size : bytes);
        automation_capture_buffer.reset();
    }

    void reset_scene() {
        // A new scene invalidates the PIE snapshot; leave play mode before replacing the
        // world so no stale entity handles survive, then clear the document and path.
        play_session.stop();
        sequencer.reset();
        document.new_document();
        landscape.set_target(kInvalidEntity);
        landscape.set_editing(false);
        prefab_scene.clear();
        editor_scene.sync();
        selection.clear();
        undo.clear();
        history.cancel();
        (void)editor_scene.create_entity("Ground", {0.0f, 0.0f, 0.0f}, 0, {0.52f, 0.54f, 0.57f, 1.0f});
        (void)editor_scene.create_entity("Box", {0.0f, 0.6f, 0.0f}, 1, {0.78f, 0.34f, 0.24f, 1.0f});
        (void)editor_scene.create_entity("Sphere", {2.2f, 0.75f, 0.2f}, 2, {0.25f, 0.55f, 0.82f, 1.0f});
        context.status = "New scene";
        missing_refs_.clear();
        recovery_paths_.clear();
        recovery_open_ = false;
        WHALE_LOG_INFO("editor", "new scene");
    }

    // E6: create a 1 km terrain with the default grass/tree paint types. The panel and
    // the Landscape menu share this entry point.
    void create_landscape_entity() {
        landscape.create_landscape();
        LandscapeComponent* terrain = landscape.component();
        if (terrain != nullptr && terrain->foliage_types.empty()) {
            (void)landscape.add_foliage_type(
                FoliageType{"assets/foliage/grass.kmesh", 200.0f, 0.6f, 0.75f, 1.25f});
            (void)landscape.add_foliage_type(
                FoliageType{"assets/foliage/tree.kmesh", 4.0f, 3.0f, 0.8f, 1.4f});
        }
        selection.set(landscape.target());
        landscape.set_editing(true);
        context.status = "Created 1 km landscape";
    }

    // Documentation screenshot and manual smoke test: sculpt ridges, fill the 10k
    // foliage budget, frame the terrain and place the brush preview over the center.
    void create_demo_landscape() {
        create_landscape_entity();
        LandscapeComponent* terrain = landscape.component();
        if (terrain == nullptr) {
            return;
        }
        landscape.brush().tool = LandscapeTool::SculptRaise;
        landscape.brush().radius = 70.0f;
        landscape.brush().falloff = 0.6f;
        landscape.brush().strength = 0.8f;
        if (landscape.update_preview(
                make_ray(Vec3{0.0f, 600.0f, 0.0f}, Vec3{0.0f, -1.0f, 0.0f}))) {
            (void)landscape.begin_stroke();
            for (u32 dab = 0; dab < 18; ++dab) {
                const f32 x = -320.0f + static_cast<f32>(dab) * 40.0f;
                const f32 z = 90.0f * std::sin(static_cast<f32>(dab) * 0.6f);
                (void)landscape.apply_dab_at(Vec3{x, 0.0f, z});
            }
            (void)landscape.end_stroke();
        }
        (void)landscape.fill_foliage_type(0, 10000);
        landscape.set_editing(true);
        selection.set(landscape.target());

        camera.set_position({0.0f, 260.0f, 560.0f});
        camera.set_orientation(0.0f, -0.4f);
        camera.set_perspective(55.0f, 0.1f, 4000.0f);
        const Vec3 target{0.0f, terrain->sample_height(0.0f, 0.0f), 0.0f};
        (void)landscape.update_preview(
            make_ray(camera.position(), normalize(target - camera.position())));
        context.status = "Landscape demo: 1 km terrain, 10k foliage";
    }

    void request_new_scene() {
        if (unsaved.request(UnsavedAction::NewScene, document.dirty())) {
            popup_to_open_ = "Unsaved Changes";
            return;
        }
        execute_unsaved_action(UnsavedAction::NewScene);
    }

    void request_open_scene() {
        if (unsaved.request(UnsavedAction::OpenScene, document.dirty())) {
            popup_to_open_ = "Unsaved Changes";
            return;
        }
        execute_unsaved_action(UnsavedAction::OpenScene);
    }

    void request_quit() {
        if (unsaved.request(UnsavedAction::Quit, document.dirty())) {
            popup_to_open_ = "Unsaved Changes";
            return;
        }
        execute_unsaved_action(UnsavedAction::Quit);
    }

    void request_delete(Entity entity) {
        if (entity == kInvalidEntity || !scene.registry().valid(entity)) {
            return;
        }
        delete_target_ = entity;
        delete_dialog_open_ = true;
        popup_to_open_ = "Delete Entity";
    }

    // The single entry point for menu, shortcut, and console Play. M12.1's recovery
    // autosave runs before a fresh session; resuming a paused session does not rewrite it.
    void start_play() {
        if (!play_session.active()) {
            std::string autosave_error;
            (void)document.autosave_before_pie(&autosave_error);
        }
        // Sequence preview must release the edit world before PIE snapshots it.
        sequencer.stop();
        play_session.play();
    }

    void open_scene_dialog() {
        std::snprintf(path_buffer_, sizeof(path_buffer_), "%s",
                      document.path().empty() ? "scene.whalescene"
                                              : document.path().string().c_str());
        popup_to_open_ = "Open Scene";
    }

    void save_document_as() {
        std::snprintf(path_buffer_, sizeof(path_buffer_), "%s",
                      document.path().empty() ? "scene.whalescene"
                                              : document.path().string().c_str());
        after_save_as_action_ = UnsavedAction::None;
        popup_to_open_ = "Save Scene As";
    }

    bool save_document() {
        // PIE previews the play clone's transforms into the edit scene every tick.
        // Saving that frame would author the animation pose; stop first, which
        // restores the authored snapshot and discards the preview.
        if (play_session.active()) {
            play_session.stop();
            if (automation != nullptr) {
                automation->note_external_edit();
            }
        }
        if (document.path().empty()) {
            save_document_as();
            return false;
        }
        std::string error;
        if (!document.save(&error)) {
            show_error("Save failed", error);
            return false;
        }
        context.status = "Saved " + document.path().filename().string();
        return true;
    }

    void execute_unsaved_action(UnsavedAction action) {
        if (unsaved.carried_choice_enabled()) {

            // `action`. Acknowledge a carried Save/Discard exactly once; the
            // Save-As deferral reaches the same function, so the resolved
            // choice is neither lost nor applied twice. No-op when opt-in OFF.
            (void)unsaved.consume_for(action);
        }
        switch (action) {
        case UnsavedAction::NewScene:
            reset_scene();
            break;
        case UnsavedAction::OpenScene:
            open_scene_dialog();
            break;
        case UnsavedAction::Quit:
            quit = true;
            break;
        case UnsavedAction::None:
            break;
        }
    }

    void show_error(std::string title, const std::string& message) {
        dialog_error_ = std::move(title) + ": " + message;
        popup_to_open_ = "Scene Error";
    }

    void handle_unsaved_choice(UnsavedChoice choice) {
        const UnsavedAction action = unsaved.action();
        unsaved.resolve(choice);
        if (choice == UnsavedChoice::Cancel || choice == UnsavedChoice::None) {
            return;
        }
        if (choice == UnsavedChoice::Discard) {
            execute_unsaved_action(action);
            return;
        }

        if (document.path().empty()) {
            after_save_as_action_ = action;
            std::snprintf(path_buffer_, sizeof(path_buffer_), "%s", "scene.whalescene");
            popup_to_open_ = "Save Scene As";
            // Deferred path: leave any carried decision in place for the
            // downstream execute_unsaved_action after the Save-As completes.
            return;
        }
        std::string error;
        if (!document.save(&error)) {
            show_error("Save failed", error);
            return;
        }
        if (unsaved.carried_choice_enabled()) {
            // Direct path (opt-in only): the decision is applied here, so
            // acknowledge the carry once; consume_for is one-shot and the
            // following execute_unsaved_action then sees None.
            (void)unsaved.consume_for(action);
        }
        execute_unsaved_action(action);
    }

    void apply_ui_scale(f32 display_scale) {
        const f32 scale = options.force_ui_scale > 0.0f ? options.force_ui_scale : display_scale;
        if (scale == last_ui_scale_) {
            return;
        }
        last_ui_scale_ = scale;
        ui::apply_editor_theme(scale);
        WHALE_LOG_INFO("editor", "UI theme scale {:.2f}", static_cast<f64>(scale));
    }

    void draw_dialogs();
    void draw_import_dialog();
    void draw_recovery_dialog();
    void on_event(const platform::Event& event) override;

    void request_import_dialog();
    void populate_import_dialog(std::vector<std::filesystem::path> paths);
    void sync_import_fields();
    void refresh_import_preview(bool force = false);
    void browse_import_sources(bool allow_multiple);
    void execute_import();
    void reimport_asset(const std::filesystem::path& asset_path);
    void reimport_changed_assets();
    void refresh_missing_references();
    void apply_recovery(usize index, AssetRecoveryAction action,
                        const std::filesystem::path& chosen);
    bool browse_recovery_file(usize index);

    void create_prefab_from_selection() {
        const Entity entity = selection.active();
        if (entity == kInvalidEntity || !scene.registry().valid(entity)) {
            context.status = "Select an entity to create a prefab";
            return;
        }
        std::string name = "Prefab";
        if (const NameComponent* component = scene.registry().try_get<NameComponent>(entity);
            component != nullptr && !component->name.empty()) {
            name = component->name;
        }
        std::string safe;
        for (const char character : name) {
            safe.push_back(std::isalnum(static_cast<unsigned char>(character)) ||
                                   character == '_' || character == '-'
                               ? character
                               : '_');
        }
        if (safe.empty()) {
            safe = "Prefab";
        }

        std::string error;
        Prefab prefab = Prefab::capture(scene, entity, scene.components(), safe, &prefab_scene,
                                        {}, &error);
        if (!error.empty() || !prefab.validate(&error)) {
            show_error("Create Prefab", error.empty() ? "capture failed" : error);
            return;
        }
        if (options.asset_root.empty()) {
            show_error("Create Prefab", "no asset root is configured");
            return;
        }
        const std::filesystem::path path = options.asset_root / (safe + ".whaleprefab");
        if (!prefab_library.save_file(path, prefab, &error)) {
            show_error("Create Prefab", error);
            return;
        }
        assets.refresh();
        context.status = "Created prefab " + path.filename().string();
        WHALE_LOG_INFO("editor.prefab", "created '{}'", path.string());
    }

    void instantiate_prefab(const std::filesystem::path& path) {
        Prefab prefab;
        std::string error;
        if (!Prefab::load(path, prefab, &error)) {
            show_error("Instantiate Prefab", error);
            return;
        }
        history.begin("Instantiate Prefab");
        Prefab& stored = prefab_library.add(std::move(prefab));
        const PrefabInstantiateResult result = prefab_scene.instantiate(stored);
        if (!result.ok()) {
            history.cancel();
            show_error("Instantiate Prefab", result.error);
            return;
        }
        (void)history.commit();
        document.mark_dirty();
        selection.set(result.root);
        context.status = "Instantiated " + path.filename().string();
    }

    void unpack_prefab(Entity entity) {
        if (!prefab_scene.is_instance_root(entity)) {
            context.status = "Selected entity is not a prefab instance root";
            return;
        }
        history.begin("Unpack Prefab");
        const usize removed = prefab_scene.unpack(entity);
        if (removed == 0u || !history.commit()) {
            history.cancel();
            return;
        }
        document.mark_dirty();
        context.status = "Unpacked prefab instance";
    }

    void refresh_prefabs() {
        if (prefab_scene.instances().empty()) {
            context.status = "No prefab instances to refresh";
            return;
        }
        history.begin("Refresh Prefab Instances");
        const PrefabRefreshResult result = prefab_scene.refresh_all();
        (void)history.commit();
        document.mark_dirty();
        std::string status = "Refreshed " + std::to_string(prefab_scene.instances().size()) +
                             " prefab instance(s)";
        if (!result.conflicts.empty()) {
            status += ", " + std::to_string(result.conflicts.size()) + " conflict(s) kept";
        }
        for (const std::string& refresh_error : result.errors) {
            WHALE_LOG_WARN("editor.prefab", "{}", refresh_error);
        }
        context.status = std::move(status);
    }

    [[nodiscard]] std::filesystem::path material_default_path() const {
        std::string filename = material_editor.graph().name;
        for (char& character : filename) {
            const bool safe = (character >= 'a' && character <= 'z') ||
                              (character >= 'A' && character <= 'Z') ||
                              (character >= '0' && character <= '9') || character == '_' ||
                              character == '-';
            if (!safe) {
                character = '_';
            }
        }
        if (filename.empty()) {
            filename = "material";
        }
        return options.asset_root / "materials" / (filename + ".whalemat");
    }

    void save_material_to_default() {
        std::filesystem::path path = material_editor.path();
        if (path.empty()) {
            path = material_default_path();
        }
        std::string error;
        if (!material_editor.save_material(path, &error)) {
            WHALE_LOG_WARN("editor", "material save failed: {}", error);
            context.status = "Material save failed: " + error;
            return;
        }
        WHALE_LOG_INFO("editor", "material saved: {}", path.string());
        context.status = "Material saved: " + path.filename().string();
    }

    void handle_material_command(const std::string& line) {
        std::string_view command(line);
        if (command.rfind("mat", 0) == 0) {
            command.remove_prefix(3);
        }
        while (!command.empty() && command.front() == ' ') {
            command.remove_prefix(1);
        }
        if (command.empty() || command == "stat") {
            WHALE_LOG_INFO("editor",
                         "material '{}' path='{}' dirty={} status={} nodes={} edges={}",
                         material_editor.graph().name,
                         material_editor.path().empty() ? std::string("<unsaved>")
                                                        : material_editor.path().string(),
                         material_editor.dirty(), material_editor.status(),
                         material_editor.graph().node_count(),
                         material_editor.graph().edge_count());
            if (material_editor.last_good_result().success) {
                WHALE_LOG_INFO("editor", "material source hash {:016x} permutation {:016x}",
                             static_cast<u64>(material_editor.last_good_result().source_hash.lo),
                             material_editor.last_good_result().permutation_key);
            }
            return;
        }
        if (command == "new") {
            material_editor.new_material("New Material", context.time_seconds);
            panel_state.material = true;
        } else if (command == "toon") {
            material_editor.author_toon_material("Toon Material", context.time_seconds);
            panel_state.material = true;
        } else if (command == "compile") {
            material_editor.request_compile(context.time_seconds, true);
        } else if (command == "save") {
            save_material_to_default();
        } else if (command.rfind("load ", 0) == 0) {
            std::string path(command.substr(5));
            std::string error;
            if (material_editor.load_material(path, context.time_seconds, &error)) {
                panel_state.material = true;
                context.status = "Material loaded: " + path;
            } else {
                WHALE_LOG_WARN("editor", "material load failed: {}", error);
                context.status = "Material load failed: " + error;
            }
        } else {
            WHALE_LOG_WARN("editor", "unknown material command '{}' (new|toon|compile|save|stat)",
                         std::string(command));
        }
    }

// Declared outside the live-coding guard on purpose: run_command() reaches these
    // two from the console in every build, and the live-coding guard used to hide
    // them from a headless/graphics build, where the calls no longer resolved.
    void configure_live_coding();
    void compile_scripts();
    void restart_editor();

    void run_command(const std::string& line) {
        const auto starts_with = [&line](const char* prefix) {
            return line.rfind(prefix, 0) == 0;
        };
        if (line.empty()) {
            return;
        }
        if (starts_with("help")) {
            WHALE_LOG_INFO("editor",
                         "commands: help, stat, play, pause, step, stop, new, open, save, reset, "
                         "quit, mat [new|toon|compile|save|load <path>|stat], compile, restart");
        } else if (starts_with("stat")) {
            WHALE_LOG_INFO("editor", "entities={} draws={} passes={} cpu={:.2f}ms",
                         stats.entities, stats.draw_calls, stats.graph_passes,
                         static_cast<f64>(stats.cpu_ms));
        } else if (starts_with("mat")) {
            handle_material_command(line);
        } else if (starts_with("play")) {
            start_play();
        } else if (starts_with("pause")) {
            play_session.pause();
        } else if (starts_with("step")) {
            play_session.step();
        } else if (starts_with("stop")) {
            play_session.stop();
        } else if (starts_with("compile")) {
            compile_scripts();
        } else if (starts_with("restart")) {
            restart_editor();
        } else if (starts_with("save")) {
            (void)save_document();
        } else if (starts_with("open")) {
            request_open_scene();
        } else if (starts_with("new")) {
            request_new_scene();
        } else if (starts_with("reset")) {
            reset_scene();
        } else if (starts_with("quit")) {
            request_quit();
        } else {
            WHALE_LOG_WARN("editor", "unknown command '{}' (try help)", line);
        }
    }

    void draw_shortcuts();
    int run(const EditorOptions& run_options);
};

inline void EditorApp::Impl::compile_scripts() {
#if defined(WHALE_EDITOR_LIVE_CODING)
    if (live_coding == nullptr) {
        context.status = "Live coding is not configured";
        WHALE_LOG_WARN("editor", "live coding is not configured; pass --live-coding --script-project");
        return;
    }
    std::string error;
    if (!live_coding->compile_now(error)) {
        context.status = "Live coding failed";
        WHALE_LOG_ERROR("editor", "{}", error);
        return;
    }
    context.status = live_coding->status_line();
    WHALE_LOG_INFO("editor", "{}", context.status);
#else
    context.status = "Live coding is not built";
    WHALE_LOG_WARN("editor", "live coding requires a build with WHALE_BUILD_SCRIPTING=ON");
#endif
}

inline void EditorApp::Impl::restart_editor() {
#if defined(WHALE_EDITOR_LIVE_CODING)
    if (live_coding == nullptr) {
        context.status = "Native hot restart is not configured";
        WHALE_LOG_WARN("editor", "no live coding session; cannot schedule a native restart");
        return;
    }
    std::string error;
    if (!live_coding->restart_native(error)) {
        context.status = "Native hot restart failed";
        WHALE_LOG_ERROR("editor", "{}", error);
        return;
    }
    // The detached replacement owns the next session; leave this one cleanly.
    quit = true;
#else
    context.status = "Native hot restart is not built";
    WHALE_LOG_WARN("editor", "native hot restart requires WHALE_BUILD_SCRIPTING=ON");
#endif
}

#if defined(WHALE_EDITOR_LIVE_CODING)
inline void EditorApp::Impl::configure_live_coding() {
    if (!options.live_coding) {
        return;
    }
    if (options.script_project.empty()) {
        WHALE_LOG_WARN("editor", "--live-coding needs --script-project; live coding stays off");
        return;
    }

    // The managed bootstrap usually sits beside the script output in the build
    // tree; derive it when the caller did not pass it explicitly.
    if (options.script_bootstrap.empty() && !options.script_assembly.empty()) {
        const std::filesystem::path candidate =
            options.script_assembly.parent_path() / "Whale.Gameplay.dll";
        if (std::filesystem::exists(candidate)) {
            options.script_bootstrap = candidate;
        }
    }

    EditorLiveCodingConfig config;
    config.build.project = options.script_project;
    config.build.assembly = options.script_assembly;
    config.build.dotnet = options.dotnet;
    config.build.source_directory = options.script_project.parent_path();
    config.build.native_sources = options.native_sources;
    if (!options.script_assembly.empty()) {
        config.build.output_directory = options.script_assembly.parent_path();
        config.build.intermediate_directory =
            options.script_assembly.parent_path() / ".live-coding-obj";
    } else {
        config.build.output_directory =
            options.script_project.parent_path() / "bin" / "live-coding";
        config.build.intermediate_directory =
            options.script_project.parent_path() / "obj" / "live-coding";
    }
    if (!options.script_bootstrap.empty()) {
        config.build.properties.push_back("WhaleGameplayDir=" +
                                          options.script_bootstrap.parent_path().string());
    }
    config.bootstrap_assembly = options.script_bootstrap;
    config.runtime_config = options.script_runtime_config;
    config.script_type = options.script_type;
    if (!options.restart_executable.empty()) {
        std::error_code cwd_error;
        config.restart_plan = make_native_restart_plan(
            options.restart_executable, options.restart_arguments,
            std::filesystem::current_path(cwd_error));
    }

    auto live = std::make_unique<EditorLiveCoding>();
    std::string error;
    if (!live->configure(config, play_session, error)) {
        WHALE_LOG_ERROR("editor", "live coding disabled: {}", error);
        return;
    }
    live_coding = std::move(live);
    WHALE_LOG_INFO("editor", "{}", live_coding->status_line());
}
#endif
