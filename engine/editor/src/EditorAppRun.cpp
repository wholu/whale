// EditorAppRun.cpp - The editor run loop and the per-frame update.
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

int EditorApp::Impl::run(const EditorOptions& run_options) {
    options = run_options;

    if (!platform::Window::initialize()) {
        WHALE_LOG_ERROR("editor", "failed to initialize the platform layer");
        return 1;
    }
    platform::WindowDesc window_desc;
    window_desc.title = "whale editor";
    window_desc.width = std::max(640u, options.width);
    window_desc.height = std::max(360u, options.height);
    if (!window.create(window_desc)) {
        WHALE_LOG_ERROR("editor", "failed to create the window");
        return 1;
    }
    // The editor drives the camera from ImGui input; right mouse must not capture the
    // pointer (samples keep the default behavior).
    window.set_right_button_capture(false);

    rhi::DeviceDesc device_desc;
    device_desc.window_handle = window.native_handle();
    device_desc.width = window.width();
    device_desc.height = window.height();
    device_desc.enable_validation = options.validation;
    device_desc.force_render_pass = options.force_render_pass;
    device_desc.application_name = "whalear-editor";
    if (!device.create(device_desc)) {
        WHALE_LOG_ERROR("editor", "failed to create the Vulkan device");
        return 1;
    }

    if (!imgui->initialize(window, device, options.ini_path)) {
        return 1;
    }
    imgui->set_frame_scale_override(options.force_ui_scale);
    apply_ui_scale(window.display_scale());

    if (!ui_renderer.create(device, options.shader_directory)) {
        return 1;
    }
    ui_renderer.set_flip_y(options.ui_flip_y);
    assets.set_root(options.asset_root);
    {
        std::string prefab_error;
        if (!prefab_library.load_directory(options.asset_root, &prefab_error) &&
            !prefab_error.empty()) {
            WHALE_LOG_WARN("editor.prefab", "{}", prefab_error);
        }
    }
    importer.set_root(options.asset_root);
    importer.set_cook_queue(std::filesystem::path(".whale") / "cook" / "queue.txt");
    thumbnails.set_root(std::filesystem::path(".whale") / "thumbs");
    browser.folder.clear();
    if (!options.import_path.empty() || options.open_import_dialog) {
        std::vector<std::filesystem::path> startup_paths;
        if (!options.import_path.empty()) {
            startup_paths.emplace_back(options.import_path);
        }
        populate_import_dialog(std::move(startup_paths));
    }
    if (!editor_scene.initialize(device, scene, options.asset_root)) {
        return 1;
    }
    if (!viewport.initialize(device, options.shader_directory, editor_scene)) {
        return 1;
    }
    if (!viewport.prepare(std::max(1u, window.width()), std::max(1u, window.height()))) {
        return 1;
    }
    refresh_viewport_texture();

    register_builtin_reflection(TypeRegistry::instance());
    panels = make_editor_panels();
    // Mosaic: --mosaic opens the panel on an authored world directory, or on
    // the deterministic 16 km demo when the directory has no manifest.
    if (!options.mosaic_directory.empty()) {
        mosaic_view = std::make_unique<MosaicView>();
        MosaicViewConfig mosaic_config;
        mosaic_config.world_directory = options.mosaic_directory;
        mosaic_config.cell_size_m = options.mosaic_cell_size;
        mosaic_config.debug = options.mosaic_debug;
        std::string mosaic_error;
        if (mosaic_view->initialize(mosaic_config, &mosaic_error, &scene)) {
            context.mosaic = mosaic_view.get();
            panel_state.mosaic = true;
            WHALE_LOG_INFO("editor", "mosaic: {}", mosaic_view->status());
        } else {
            WHALE_LOG_WARN("editor", "mosaic disabled: {}", mosaic_error);
            mosaic_view.reset();
        }
    }
    // F1: open the Sprout tab, optionally loading the requested graph.
    if (!options.sprout_graph.empty()) {
        std::string sprout_error;
        if (sprout_session.load(options.sprout_graph, &sprout_error)) {
            panel_state.sprout = true;
        } else {
            WHALE_LOG_WARN("editor.sprout", "{}", sprout_error);
        }
    } else if (options.open_sprout) {
        panel_state.sprout = true;
    }
#if defined(WHALE_EDITOR_LIVE_CODING)
    configure_live_coding();
#endif

    // E4: the blueprint demo is always available in the panel; --blueprint runs
    // one tick to the decrement breakpoint so the screenshot opens paused.
    blueprint.load_demo();
    if (options.open_blueprint) {
        blueprint.prepare_debug_demo();
    }

    // E6: --mm-debug bakes the demo library so the panel opens with a populated
    // overlay; --mm-db additionally loads a saved image (search and overlay work
    // even when the library only supplies the source clips).
    if (options.mm_debug || !options.mm_database.empty()) {
        panel_state.motion = true;
        context.motion = &motion;
        std::filesystem::path library = options.asset_root / "character.gltf";
        if (!options.mm_library.empty()) {
            library = options.mm_library;
        }
        std::string motion_error;
        if (!motion.load_demo(library, &motion_error)) {
            WHALE_LOG_WARN("editor", "motion demo library failed: {}", motion_error);
        } else if (!motion.bake({}, &motion_error)) {
            WHALE_LOG_WARN("editor", "motion demo bake failed: {}", motion_error);
        }
        if (!options.mm_database.empty() &&
            !motion.load_database(options.mm_database, &motion_error)) {
            WHALE_LOG_WARN("editor", "motion database load failed: {}", motion_error);
        }
        if (motion.preview_ready()) {
            // One deterministic second of locomotion fills the candidate and
            // trajectory overlay before the screenshot/manual session starts.
            motion.set_paused(false);
            motion.set_intent_velocity({0.0f, 0.0f, 1.6f});
            motion.set_intent_yaw_rate(0.35f);
            for (u32 step = 0; step < 30; ++step) {
                motion.advance(1.0f / 60.0f);
            }
            motion.set_paused(true);
        }
        motion.set_live_reload(!motion.database_path().empty());
        context.status = "Motion matching: bake, tuning, preview, overlay";
    }

    // Start with a meaningful selection so the inspector has content on the first frame
    // (and in the documentation screenshot).
    for (Entity entity : scene.registry().entities()) {
        const NameComponent* name = scene.registry().try_get<NameComponent>(entity);
        if (name != nullptr && name->name == "Box") {
            selection.set(entity);
            break;
        }
    }

    if (options.multi_edit_demo) {
        // Five renderable entities share Transform, Renderable, and Editor Material.
        // Slight material differences make the mixed markers and matrix columns visible
        // without saving anything.
        selection.clear();
        Entity active_box = kInvalidEntity;
        for (Entity entity : scene.registry().entities()) {
            if (!scene.registry().has<RenderableComponent>(entity)) {
                continue;
            }
            selection.add(entity);
            const NameComponent* name = scene.registry().try_get<NameComponent>(entity);
            if (name == nullptr) {
                continue;
            }
            if (name->name == "Box") {
                active_box = entity;
            } else if (name->name == "Metal Box") {
                if (auto* material = scene.registry().try_get<EditorMaterialComponent>(entity)) {
                    material->metallic = 0.85f;
                }
            } else if (name->name == "Sphere") {
                if (auto* material = scene.registry().try_get<EditorMaterialComponent>(entity)) {
                    material->metallic = 0.25f;
                }
            } else if (name->name == "Sphere 2") {
                if (auto* material = scene.registry().try_get<EditorMaterialComponent>(entity)) {
                    material->roughness = 0.15f;
                }
            }
        }
        if (active_box != kInvalidEntity) {
            selection.remove(active_box);
            selection.add(active_box);
        }
        panel_state.matrix = true;
        context.status = "Multi-edit demo: batch inspector and Property Matrix";
    }

    context.viewport_width = device.width();
    context.viewport_height = device.height();
    context.status = "Ready";
    camera.set_position({7.0f, 5.0f, 10.0f});
    camera.set_orientation(-0.61f, -0.37f);
    camera.set_perspective(55.0f, 0.1f, 300.0f);

    if (options.demo_landscape) {
        create_demo_landscape();
    }

    // Attach after the startup scene and selection exist so revision 1 is the
    // document the human and the MCP client both see.
    start_automation();

    WHALE_LOG_INFO("editor", "editor ready: {} assets, {} reflected components",
                 assets.entries().size(), TypeRegistry::instance().components().size());

    const auto start = std::chrono::steady_clock::now();
    auto previous_time = start;
    auto last_autosave = start;
    constexpr auto kAutosaveInterval = std::chrono::minutes(5);
    u32 rendered_frames = 0;
    while (!quit) {
        window.poll_events(nullptr, this);
        if (window.should_close()) {
            window.clear_close_request();
            request_quit();
        }
        if (quit) {
            break;
        }

        // One pump per frame on the scene thread. Automation edits are visible
        // to the rest of this frame; PIE controls run before play_session.update().
        // Only a live listener can have queued work; after stop() the endpoint
        // no longer advertises a port and idle pumps dispatch nothing.
        if (automation_server != nullptr && automation_server->is_listening()) {
            (void)automation_server->pump();
        }

        apply_ui_scale(window.display_scale());
        const auto autosave_now = std::chrono::steady_clock::now();
        if (document.dirty() && autosave_now - last_autosave >= kAutosaveInterval) {
            std::string autosave_error;
            if (!document.autosave(&autosave_error)) {
                WHALE_LOG_WARN("editor", "autosave failed: {}", autosave_error);
            }
            last_autosave = autosave_now;
        }

        const std::string title = document.display_title();
        if (title != last_window_title_) {
            last_window_title_ = title;
            window.set_title(title);
        }

        u32 width = 0;
        u32 height = 0;
        if (window.consume_resize(width, height)) {
            device.resize(width, height);
        }
        if (window.minimized()) {
            fail_pending_automation_capture(device, "the editor window is minimized");
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            continue;
        }
        if (options.resize_stress && rendered_frames > 0 && rendered_frames % 30 == 0) {
            const bool large = ((rendered_frames / 30) % 2) == 0;
            window.set_size(large ? 1800u : 1200u, large ? 1000u : 720u);
        }

        const auto now = std::chrono::steady_clock::now();
        const f32 delta_time =
            std::min(static_cast<f32>(std::chrono::duration<f64>(now - previous_time).count()), 0.1f);
        previous_time = now;

        if (viewport.prepare(context.viewport_width, context.viewport_height)) {
            refresh_viewport_texture();
        }

        context.frame_index = device.frame_index();
        context.time_seconds += static_cast<f64>(delta_time);
        if (context.motion != nullptr) {
            if (!context.motion->paused()) {
                context.motion->advance(delta_time);
            }
            std::string reload_error;
            static_cast<void>(context.motion->poll_live_reload(&reload_error));
        }
        // E3: advance the debounced material compiler even when its tab is hidden.
        material_editor.set_clock(context.time_seconds);
        material_editor.tick(context.time_seconds);
        context.stats.entities = static_cast<u32>(scene.registry().live_count());
        context.stats.draw_calls = editor_scene.draw_call_count();
        context.stats.graph_passes = viewport.pass_count();
#if defined(WHALE_EDITOR_LIVE_CODING)
        if (live_coding != nullptr) {
            // Drive the watcher/compiler first; a completed build schedules the
            // ALC swap, and the play tick below commits it at the frame boundary.
            live_coding->poll(static_cast<f64>(context.time_seconds), selection.active());
        }
#endif
        // Single PIE hook: advance the play world and mirror it for the editor viewport.
        play_session.update(delta_time);
        if (sequencer.pie_active() && !play_session.active()) {
            sequencer.end_pie();
        }
        if (!play_session.active()) {
            sequencer.update(delta_time);
        }
        if (sequencer.active()) {
            if (const std::optional<SequenceCameraPose> pose = sequencer.player().camera_pose()) {
                camera.set_position(pose->position);
                camera.set_orientation(pose->yaw, pose->pitch);
            }
        }
        // Blueprint VMs run their Tick event with the same fixed frame while PIE
        // is playing; a breakpoint pause simply stops this call.
        if (play.playing) {
            blueprint.tick(delta_time);
        }
        // Mosaic streams around the editor viewport camera. The panel only
        // reads the session; the partition is advanced here once per frame.
        if (mosaic_view != nullptr) {
            mosaic_view->tick(scene, camera.position(), delta_time);
        }

        imgui->begin_frame();
        draw_dockspace(*this);
        for (const std::unique_ptr<Panel>& panel : panels) {
            panel->draw(context);
        }
        // A freshly built layout selects the last-docked center tab. Make the
        // viewport the visible default unless the caller explicitly asked for the
        // Blueprint demo tab.
        if (layout_built) {
            if (!options.open_blueprint) {
                ImGui::SetWindowFocus(viewport_panel_name());
            }
            if (context.motion != nullptr) {
                ImGui::SetWindowFocus(motion_panel_name());
            }
            layout_built = false;
        }
        if (options.demo_landscape && rendered_frames == 1u) {
            ImGui::SetWindowFocus(landscape_panel_name());
        }
        if (options.open_sprout && rendered_frames < 2) {
            ImGui::SetWindowFocus(sprout_panel_name());
        }
        if (panel_state.mosaic && rendered_frames < 2) {
            ImGui::SetWindowFocus(mosaic_panel_name());
        }
        // The Blueprint window is created by its first draw, so focus it after the
        // panels for the documentation screenshot.
        if (options.open_blueprint && rendered_frames < 2) {
            ImGui::SetWindowFocus(blueprint_panel_name());
        }
        draw_shortcuts();
        if (options.debug_ui_orientation) {
            draw_orientation_overlay();
        }
        // Exact external-edit call site: after every panel, menu, dialog, and
        // shortcut for this frame. A human record/undo/redo/clear bumps the
        // undo generation; the automation revision follows once.
        sync_automation_external_edits();
        imgui->end_frame();

        ImDrawData* draw_data = imgui->draw_data();
        if (draw_data != nullptr) {
            stats.ui_vertices = static_cast<u32>(draw_data->TotalVtxCount);
        }
        const ImGuiIO& io = ImGui::GetIO();
        const u32 ui_target_width = static_cast<u32>(std::max(
            1.0, static_cast<f64>(io.DisplaySize.x) * static_cast<f64>(io.DisplayFramebufferScale.x)));
        const u32 ui_target_height = static_cast<u32>(std::max(
            1.0, static_cast<f64>(io.DisplaySize.y) * static_cast<f64>(io.DisplayFramebufferScale.y)));

        if (!device.begin_frame()) {
            fail_pending_automation_capture(device, "the device could not begin a frame");
            continue;
        }
        const auto scene_start = std::chrono::steady_clock::now();
        viewport.render(device.command_list(), camera, context.viewport_width, context.viewport_height);
        // pie.capture is queued by pump(); record the same frame's resolved
        // viewport here, then read the staging buffer after end_frame().
        if (automation_capture_pending && viewport.texture() != nullptr) {
            const u64 capture_size =
                static_cast<u64>(viewport.width()) * viewport.height() * 4u;
            automation_capture_buffer =
                device.create_buffer(nullptr, capture_size, rhi::BufferUsage::Staging);
            automation_capture_recorded =
                automation_capture_buffer != nullptr &&
                device.capture_texture(*viewport.texture(), *automation_capture_buffer, 0,
                                       &automation_capture_ticket);
        }
        const auto ui_start = std::chrono::steady_clock::now();
        ui_renderer.render(device.command_list(), draw_data, ui_target_width, ui_target_height);
        stats.scene_ms =
            std::chrono::duration<f32, std::milli>(ui_start - scene_start).count();

        const bool final_frame = options.frames != 0 && rendered_frames + 1 >= options.frames;
        if (final_frame && !options.screenshot.empty()) {
            const u64 size = static_cast<u64>(device.width()) * device.height() * 4;
            capture_buffer = device.create_buffer(nullptr, size, rhi::BufferUsage::Staging);
            capture_recorded =
                capture_buffer != nullptr && device.capture_texture(device.backbuffer(), *capture_buffer);
            WHALE_LOG_INFO("editor", "screenshot staged: {}", capture_recorded);
        }

        device.end_frame();
        if (automation_capture_pending) {
            const auto status = device.wait_readback(automation_capture_ticket);
            if (status == rhi::ReadbackStatus::Ok) {
                finish_automation_capture(device);
            } else if (status != rhi::ReadbackStatus::Timeout) {
                fail_pending_automation_capture(device, rhi::readback_status_name(status));
                continue;
            }
            // Timeout: keep the buffer and ticket live; the next frame retries the
            // bounded wait. Freeing here would race the still-recording copy.
        }
        const auto frame_end = std::chrono::steady_clock::now();
        stats.cpu_ms = std::chrono::duration<f32, std::milli>(frame_end - now).count();
        stats.ui_ms = std::chrono::duration<f32, std::milli>(frame_end - ui_start).count();
        stats.push(stats.cpu_ms);
        ++rendered_frames;

        if (options.frames != 0 && rendered_frames >= options.frames) {
            break;
        }
    }

    // Stop the endpoint before the scene, document, and play session it borrows
    // are destroyed. The socket threads are joined by AutomationServer::stop().
    if (automation_server != nullptr) {
        automation_server->stop();
        automation_server.reset();
    }
    automation.reset();

    device.wait_idle();
    const f64 elapsed = std::chrono::duration<f64>(std::chrono::steady_clock::now() - start).count();
    WHALE_LOG_INFO("editor", "rendered {} frame(s) in {:.2f}s", rendered_frames, elapsed);

    if (!options.screenshot.empty()) {
        std::vector<u8> pixels;
        const u32 frame_width = device.width();
        const u32 frame_height = device.height();
        const u64 size = static_cast<u64>(frame_width) * frame_height * 4;
        if (capture_recorded && capture_buffer && capture_buffer->size() >= size) {
            pixels.resize(static_cast<usize>(size));
            if (capture_buffer->read(pixels.data(), size)) {
                const bool bgra = device.swapchain_format() == rhi::TextureFormat::Bgra8Srgb;
                if (write_capture_png(options.screenshot, pixels, frame_width, frame_height, bgra)) {
                    WHALE_LOG_INFO("editor", "wrote screenshot '{}'", options.screenshot);
                } else {
                    WHALE_LOG_ERROR("editor", "failed to write '{}'", options.screenshot);
                }
            }
        } else {
            WHALE_LOG_ERROR("editor", "failed to capture the backbuffer");
        }
    }

    imgui->save_layout();
    if (viewport_texture != 0) {
        imgui->remove_texture(viewport_texture);
        viewport_texture = 0;
        context.viewport_texture = 0;
    }
    panels.clear();
    viewport.destroy();
    editor_scene.destroy();
    ui_renderer.destroy();
    capture_buffer.reset();
    imgui->shutdown();
    device.destroy();
    window.destroy();
    platform::Window::shutdown();
    return 0;
}


} // namespace whale::editor
