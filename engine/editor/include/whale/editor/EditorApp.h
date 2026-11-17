#pragma once

#include "whale/core/Config.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace whale::editor {

struct EditorOptions {
    u32 frames = 0;
    u32 width = 1600;
    u32 height = 900;
    bool validation = kDebugBuild;
    bool force_render_pass = false;
    bool resize_stress = false;
    bool debug_ui_orientation = false;
    // Debug escape hatch for drivers/surfaces that present the acquired image with the
    // opposite vertical orientation. Flips only the UI composite UV, never the style.
    bool ui_flip_y = true;
    f32 force_ui_scale = 0.0f;
    std::string screenshot;
    std::string ini_path = ".whale/editor-v2.ini";
    std::filesystem::path asset_root;
    std::filesystem::path shader_directory;
    // E1: open the import settings modal on launch with this source (documentation
    // screenshot and manual smoke test). Empty means no auto-open.
    std::string import_path;
    bool open_import_dialog = false;

    bool multi_edit_demo = false;
    // E6: build the 1 km terrain + 10k foliage demo scene before the first frame
    // (documentation screenshot and manual smoke test).
    bool demo_landscape = false;
    // E4: load the demo door graph, run one tick to a breakpoint, and focus the
    // Blueprint tab (documentation screenshot and manual smoke test).
    bool open_blueprint = false;
    // F1: open the Sprout authoring tab, optionally loading this graph immediately.
    bool open_sprout = false;
    std::string sprout_graph;
    // Mosaic: stream an authored world directory (world.whaleworld + actors/).
    // An empty directory never opens the panel; --mosaic always sets it.
    std::string mosaic_directory;
    f32 mosaic_cell_size = 256.0f;
    bool mosaic_debug = false;

    // E8 live coding. `live_coding` enables the watcher/compiler; compiling works
    // without a script assembly (diagnostics only), swapping needs assembly +
    // script_type + bootstrap.
    // E6: open the motion-matching panel with a baked demo database (and load
    // this .kmm when set). `mm_bake` is handled headlessly in main.cpp.
    bool mm_debug = false;
    std::string mm_database;
    std::string mm_library;
    // Headless bake destination. When set, main.cpp bakes and exits before the
    // window/device startup path.
    std::string mm_bake;

    bool live_coding = false;
    std::filesystem::path script_project;
    std::filesystem::path script_assembly;
    std::filesystem::path script_bootstrap;
    std::filesystem::path script_runtime_config;
    std::string script_type = "ScriptGame.SpinBehaviour, ScriptGame";
    std::filesystem::path dotnet = "dotnet";
    std::vector<std::filesystem::path> native_sources;
    // Native hot-restart fallback: re-run this executable with the same args.
    std::filesystem::path restart_executable;
    std::vector<std::string> restart_arguments;

    // Live automation endpoint. `--automation-port 0` asks the OS for an ephemeral
    // port; `automation_requested` distinguishes that from "no endpoint". When set,
    // the editor attaches the existing scene/document/undo/selection and PIE session
    // and pumps one loopback server on the frame thread.
    bool automation_requested = false;
    u32 automation_port = 0;
    std::string automation_token;
    bool automation_writes = false;
    std::filesystem::path automation_project;
};

// The editor shell: window, device, ImGui layer, docking layout, scene, viewport,
// panels, and the frame loop. Owning it in a small PIMPL keeps imgui/Vulkan headers
// out of the sample's main translation unit.
class EditorApp {
public:
    EditorApp();
    ~EditorApp();

    EditorApp(const EditorApp&) = delete;
    EditorApp& operator=(const EditorApp&) = delete;

    [[nodiscard]] int run(const EditorOptions& options);

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

} // namespace whale::editor
