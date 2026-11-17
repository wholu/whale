#pragma once

#include "whale/editor/AssetDatabase.h"
#include "whale/editor/ContentBrowser.h"
#include "whale/editor/EditorState.h"
#include "whale/editor/SceneDocument.h"
#include "whale/editor/SceneEdit.h"
#include "whale/editor/Selection.h"
#include "whale/editor/ThumbnailCache.h"
#include "whale/editor/UndoStack.h"
#include "whale/renderer/Camera.h"
#include "whale/scene/Scene.h"
#include "whale/ui/ImGuiLayer.h"

#include "imgui.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace whale {
class LandscapeEditor;
}

namespace whale::editor {

class BlueprintSession;
class EditorScene;
class MosaicView;
class PrefabScene;
class ViewportRenderer;
class Sequencer;
class MaterialEditorState;
}

namespace whale::sprout {
class EditorSession;
}

namespace whale::editor {

class MotionEditorSession;

// Everything a panel may touch. Panels own no world data; they mutate the scene or
// call into the editor services through this context.
struct EditorContext {
    Scene& scene;
    Selection& selection;
    UndoStack& undo;
    SceneDocument& document;
    SceneSnapshotHistory& history;
    UnsavedPrompt& unsaved;
    AssetDatabase& assets;
    renderer::Camera& camera;
    ui::ImGuiLayer& ui;
    ViewportRenderer& viewport;
    EditorScene& editor_scene;
    FrameStats& stats;
    PanelState& panels;
    PlayState& play;

    bool& quit;
    bool& reset_layout;

    ImTextureID viewport_texture = 0;
    // Pixel size requested by the viewport panel for the next rendered frame.
    u32 viewport_width = 1;
    u32 viewport_height = 1;
    bool viewport_hovered = false;
    bool viewport_focused = false;

    u64 frame_index = 0;
    f64 time_seconds = 0.0;
    std::string status;
    // Console command dispatch owned by EditorApp.
    std::function<void(const std::string&)> command;
    // Viewport input owns relative capture while the right button is held. Panels call
    // these instead of touching the platform window directly so the M13 viewport code
    // only depends on this context.
    std::function<void(bool)> set_mouse_capture;
    std::function<bool()> mouse_captured;
    std::function<void(f32&, f32&)> mouse_delta;
    // Every delete path (menu, key, hierarchy button/context) goes through the same
    // subtree confirmation in EditorApp.
    std::function<void(Entity)> request_delete;

    // E1 services. The panels read thumbnails and browser query state but never
    // own the pipeline or the disk cache.
    ThumbnailCache* thumbnails = nullptr;
    ContentBrowserState* browser = nullptr;
    std::function<void()> request_import;
    std::function<void(const std::filesystem::path&)> request_reimport;


    // E4: sequencer service owned by EditorApp. Null in headless hosts.
    Sequencer* sequencer = nullptr;
    // E6 landscape/foliage authoring session. Null in headless hosts.
    LandscapeEditor* landscape = nullptr;
    // E4: graph document, VM and debugger owned by EditorApp. Null in tests and
    // non-editor hosts.
    BlueprintSession* blueprint = nullptr;

    // E2: prefab placement state and the three operations panels may request.
    PrefabScene* prefabs = nullptr;
    std::function<void()> request_create_prefab;
    std::function<void(const std::filesystem::path&)> request_instantiate_prefab;
    std::function<void(Entity)> request_unpack_prefab;
    std::function<void()> request_refresh_prefabs;

    // E3: graph authoring state. The panel renders it; EditorApp owns the instance and
    // ticks the debounced compiler. Null in hosts that do not create an editor.
    MaterialEditorState* material = nullptr;
    // F1: procedural forest authoring. Null in headless hosts.
    whale::sprout::EditorSession* sprout = nullptr;
    // Mosaic cell-streaming session owned by EditorApp. Null unless --mosaic
    // was passed.
    MosaicView* mosaic = nullptr;

    // E6 motion matching bake/preview session. Panels only read the session and
    // drive the public tuning API; the app owns the instance. Null in headless
    // hosts and when the MM panel is not enabled.
    MotionEditorSession* motion = nullptr;
};

class Panel {
public:
    virtual ~Panel() = default;
    [[nodiscard]] virtual const char* name() const = 0;
    virtual void draw(EditorContext& context) = 0;
};

// Panel implementations live in their own translation units; the layout depends on stable names.
[[nodiscard]] const char* hierarchy_panel_name();
[[nodiscard]] const char* inspector_panel_name();
[[nodiscard]] const char* viewport_panel_name();
[[nodiscard]] const char* asset_panel_name();
[[nodiscard]] const char* console_panel_name();
[[nodiscard]] const char* stats_panel_name();
[[nodiscard]] const char* anim_graph_panel_name();
[[nodiscard]] const char* sequencer_panel_name();
[[nodiscard]] const char* property_matrix_panel_name();
[[nodiscard]] const char* landscape_panel_name();
[[nodiscard]] const char* blueprint_panel_name();
[[nodiscard]] const char* material_panel_name();
[[nodiscard]] const char* sprout_panel_name();
[[nodiscard]] const char* motion_panel_name();
[[nodiscard]] const char* mosaic_panel_name();

[[nodiscard]] std::vector<std::unique_ptr<Panel>> make_editor_panels();
[[nodiscard]] std::unique_ptr<Panel> make_stats_panel();
[[nodiscard]] std::unique_ptr<Panel> make_console_panel();
[[nodiscard]] std::unique_ptr<Panel> make_landscape_panel();
[[nodiscard]] std::unique_ptr<Panel> make_asset_browser_panel();
[[nodiscard]] std::unique_ptr<Panel> make_hierarchy_panel();
[[nodiscard]] std::unique_ptr<Panel> make_inspector_panel();
[[nodiscard]] std::unique_ptr<Panel> make_viewport_panel();
[[nodiscard]] std::unique_ptr<Panel> make_blueprint_panel();
// A1 implementation and factory live in AnimGraphPanel.cpp.
[[nodiscard]] std::unique_ptr<Panel> make_anim_graph_panel();
// Defined in SequencerPanel.cpp; kept separate so the timeline stays out of the
// already large general panel translation unit.
[[nodiscard]] std::unique_ptr<Panel> make_sequencer_panel();
// The property matrix lives in its own translation unit so the inspector and the grid
// share only the headless model in PropertyMatrix.h.
[[nodiscard]] std::unique_ptr<Panel> make_property_matrix_panel();
// Defined in MaterialPanel.cpp (graphics-only) so the core stays ImGui-free.
[[nodiscard]] std::unique_ptr<Panel> make_material_panel();
// Defined in SproutPanel.cpp; the model is in whale_sprout so it stays headless-testable.
[[nodiscard]] std::unique_ptr<Panel> make_sprout_panel();
// Defined in MotionPanel.cpp: database browser, bake/rebake, weight sliders,
// playback controls, orbit preview, and the live cost/candidate overlay.
[[nodiscard]] std::unique_ptr<Panel> make_motion_panel();
// Defined in MosaicPanel.cpp. The model (MosaicView) lives in editor core so
// the grid math and minimap projection stay headless-testable.
[[nodiscard]] std::unique_ptr<Panel> make_mosaic_panel();

} // namespace whale::editor
