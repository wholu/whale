#include "whale/core/AppPaths.h"
#include "whale/core/Log.h"
#include "whale/editor/EditorApp.h"
#include "whale/editor/MotionEditor.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>

namespace {

struct Options {
    whale::editor::EditorOptions editor;
};

Options parse_options(int argc, char** argv) {
    Options parsed;
    parsed.editor.validation = whale::kDebugBuild;
    for (int index = 1; index < argc; ++index) {
        if (std::strcmp(argv[index], "--frames") == 0 && index + 1 < argc) {
            parsed.editor.frames = static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--width") == 0 && index + 1 < argc) {
            parsed.editor.width = static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--height") == 0 && index + 1 < argc) {
            parsed.editor.height = static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--debug-ui-orientation") == 0) {
            parsed.editor.debug_ui_orientation = true;
        } else if (std::strcmp(argv[index], "--ui-flip-y") == 0) {
            parsed.editor.ui_flip_y = true;
        } else if (std::strcmp(argv[index], "--no-ui-flip-y") == 0) {
            parsed.editor.ui_flip_y = false;
        } else if (std::strcmp(argv[index], "--ui-scale") == 0 && index + 1 < argc) {
            parsed.editor.force_ui_scale = static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
        } else if (std::strcmp(argv[index], "--no-validation") == 0) {
            parsed.editor.validation = false;
        } else if (std::strcmp(argv[index], "--validation") == 0) {
            parsed.editor.validation = true;
        } else if (std::strcmp(argv[index], "--no-dynamic") == 0) {
            parsed.editor.force_render_pass = true;
        } else if (std::strcmp(argv[index], "--resize-stress") == 0) {
            parsed.editor.resize_stress = true;
        } else if (std::strcmp(argv[index], "--screenshot") == 0 && index + 1 < argc) {
            parsed.editor.screenshot = argv[++index];
        } else if (std::strcmp(argv[index], "--ini") == 0 && index + 1 < argc) {
            parsed.editor.ini_path = argv[++index];
        } else if (std::strcmp(argv[index], "--assets") == 0 && index + 1 < argc) {
            parsed.editor.asset_root = argv[++index];
        } else if (std::strcmp(argv[index], "--import") == 0 && index + 1 < argc) {
            parsed.editor.import_path = argv[++index];
            parsed.editor.open_import_dialog = true;
        } else if (std::strcmp(argv[index], "--import-dialog") == 0) {
            parsed.editor.open_import_dialog = true;
        } else if (std::strcmp(argv[index], "--multi-edit-demo") == 0) {
            parsed.editor.multi_edit_demo = true;
        } else if (std::strcmp(argv[index], "--demo-landscape") == 0) {
            parsed.editor.demo_landscape = true;
        } else if (std::strcmp(argv[index], "--blueprint") == 0) {
            parsed.editor.open_blueprint = true;
        } else if (std::strcmp(argv[index], "--sprout") == 0 && index + 1 < argc) {
            parsed.editor.sprout_graph = argv[++index];
            parsed.editor.open_sprout = true;
        } else if (std::strcmp(argv[index], "--sprout-panel") == 0) {
            parsed.editor.open_sprout = true;
        } else if (std::strcmp(argv[index], "--mosaic") == 0 && index + 1 < argc) {
            parsed.editor.mosaic_directory = argv[++index];
        } else if (std::strcmp(argv[index], "--mosaic-cell-size") == 0 && index + 1 < argc) {
            parsed.editor.mosaic_cell_size =
                static_cast<whale::f32>(std::strtod(argv[++index], nullptr));
        } else if (std::strcmp(argv[index], "--mosaic-debug") == 0) {
            parsed.editor.mosaic_debug = true;
        } else if (std::strcmp(argv[index], "--live-coding") == 0) {
            parsed.editor.live_coding = true;
        } else if (std::strcmp(argv[index], "--no-live-coding") == 0) {
            parsed.editor.live_coding = false;
        } else if (std::strcmp(argv[index], "--script-project") == 0 && index + 1 < argc) {
            parsed.editor.script_project = argv[++index];
            parsed.editor.live_coding = true;
        } else if (std::strcmp(argv[index], "--script-assembly") == 0 && index + 1 < argc) {
            parsed.editor.script_assembly = argv[++index];
        } else if (std::strcmp(argv[index], "--script-bootstrap") == 0 && index + 1 < argc) {
            parsed.editor.script_bootstrap = argv[++index];
        } else if (std::strcmp(argv[index], "--script-runtime-config") == 0 && index + 1 < argc) {
            parsed.editor.script_runtime_config = argv[++index];
        } else if (std::strcmp(argv[index], "--script-type") == 0 && index + 1 < argc) {
            parsed.editor.script_type = argv[++index];
        } else if (std::strcmp(argv[index], "--dotnet") == 0 && index + 1 < argc) {
            parsed.editor.dotnet = argv[++index];
        } else if (std::strcmp(argv[index], "--native-source") == 0 && index + 1 < argc) {
            parsed.editor.native_sources.emplace_back(argv[++index]);
        } else if (std::strcmp(argv[index], "--mm-debug") == 0) {
            parsed.editor.mm_debug = true;
        } else if (std::strcmp(argv[index], "--mm-db") == 0 && index + 1 < argc) {
            parsed.editor.mm_database = argv[++index];
            parsed.editor.mm_debug = true;
        } else if (std::strcmp(argv[index], "--mm-library") == 0 && index + 1 < argc) {
            parsed.editor.mm_library = argv[++index];
        } else if (std::strcmp(argv[index], "--mm-bake") == 0 && index + 1 < argc) {
            parsed.editor.mm_bake = argv[++index];
        } else if (std::strcmp(argv[index], "--automation-port") == 0 && index + 1 < argc) {
            parsed.editor.automation_requested = true;
            parsed.editor.automation_port =
                static_cast<whale::u32>(std::strtoul(argv[++index], nullptr, 10));
        } else if (std::strcmp(argv[index], "--automation-token") == 0 && index + 1 < argc) {
            parsed.editor.automation_requested = true;
            parsed.editor.automation_token = argv[++index];
        } else if (std::strcmp(argv[index], "--automation-writes") == 0) {
            parsed.editor.automation_writes = true;
        } else if (std::strcmp(argv[index], "--automation-project") == 0 && index + 1 < argc) {
            parsed.editor.automation_project = argv[++index];
        } else if (std::strcmp(argv[index], "--help") == 0) {
            std::printf("usage: whale_editor [--frames N] [--width W] [--height H] "
                        "[--validation|--no-validation] [--no-dynamic] [--resize-stress] "
                        "[--screenshot out.ppm] [--ini path] [--assets dir] "
                        "[--import path] [--import-dialog] [--multi-edit-demo] "
                        "[--demo-landscape] [--blueprint] [--sprout graph.sprout.json] [--sprout-panel] "
                        "[--mosaic dir] [--mosaic-cell-size M] [--mosaic-debug] "
                        "[--debug-ui-orientation] [--ui-flip-y] [--ui-scale S] "
                        "[--live-coding] [--script-project path] [--script-assembly path] "
                        "[--script-bootstrap path] [--script-type name] [--dotnet path] "
                        "[--native-source path] [--mm-debug] [--mm-db path] [--mm-library path] "
                        "[--mm-bake directory] [--automation-port N --automation-token TOKEN "
                        "[--automation-writes] [--automation-project DIR]]\n"
                        "Editor controls: RMB look, MMB look, wheel dolly, WASD/QE move, "
                        "Ctrl+Z/Ctrl+Y undo/redo, Ctrl+I import, Del delete, F9 compile scripts.\n"
                        "Motion matching: --mm-bake writes <dir>/motion.kmm + manifest headlessly; "
                        "--mm-debug opens the panel with a baked demo; --mm-db loads an image.\n"
                        "Mosaic: --mosaic <dir> opens the residency/minimap panel; a deterministic "
                        "demo is generated when world.whaleworld is absent.\n");
        }
    }
    return parsed;
}

whale::editor::EditorOptions resolve_paths(whale::editor::EditorOptions options, const char* executable) {
    const std::filesystem::path executable_path(executable != nullptr ? executable : "");
    const std::filesystem::path executable_directory = executable_path.parent_path();

    if (options.asset_root.empty()) {
        options.asset_root = whale::core::resolve_runtime_directory(executable_path, "assets", "cube.gltf");
        if (!std::filesystem::exists(options.asset_root / "cube.gltf")) {
#if defined(WHALE_EDITOR_ASSET_DIR)
            options.asset_root = WHALE_EDITOR_ASSET_DIR;
#endif
        }
    }
    if (options.shader_directory.empty()) {
        options.shader_directory =
            whale::core::resolve_runtime_directory(executable_path, "shaders", "pbr.vert.spv");
        if (!std::filesystem::exists(options.shader_directory / "pbr.vert.spv")) {
#if defined(WHALE_EDITOR_SHADER_DIR)
            options.shader_directory = WHALE_EDITOR_SHADER_DIR;
#endif
        }
    }
    if (options.ini_path.empty()) {
        // The install tree is read-only for standard users (Program Files,
        // /usr, a signed .app). Keep editor state in the per-user data
        // directory and fall back to the old beside-the-exe location only when
        // no environment base exists.
        const std::filesystem::path user_data = whale::core::user_data_directory("whale");
        if (!user_data.empty()) {
            options.ini_path = (user_data / "editor.ini").string();
        } else {
            options.ini_path = (executable_directory / ".whale" / "editor.ini").string();
        }
    }
    return options;
}

// Headless bake path. It links the same editor-core session used by the panel so
// the CLI, the tests, and the panel share one manifest and one deterministic
// image. No window or device is created.
int run_mm_bake(const whale::editor::EditorOptions& options) {
    const std::filesystem::path library =
        options.mm_library.empty() ? options.asset_root / "character.gltf"
                                   : std::filesystem::path(options.mm_library);
    whale::editor::MotionEditorSession session;
    std::string error;
    if (!session.load_demo(library, &error)) {
        std::fprintf(stderr, "mm bake: %s\n", error.c_str());
        return 1;
    }
    if (!session.bake({}, &error)) {
        std::fprintf(stderr, "mm bake: %s\n", error.c_str());
        return 1;
    }
    if (!session.save_bake(options.mm_bake, "motion", &error)) {
        std::fprintf(stderr, "mm bake: %s\n", error.c_str());
        return 1;
    }

    // A short deterministic playback gives a representative search time and
    // proves the database can drive the preview immediately after the bake.
    whale::f64 search_total = 0.0;
    whale::f64 search_max = 0.0;
    constexpr whale::u32 kPlaybackSteps = 180;
    session.set_paused(false);
    for (whale::u32 step = 0; step < kPlaybackSteps; ++step) {
        whale::anim::MotionIntent intent;
        intent.desired_velocity = {0.0f, 0.0f, 2.0f};
        intent.desired_yaw_rate = 0.35f;
        session.set_intent(intent);
        session.advance(1.0f / 60.0f);
        const whale::f64 search_ms = static_cast<whale::f64>(session.debug().search_ms);
        search_total += search_ms;
        search_max = std::max(search_max, search_ms);
    }
    session.set_paused(true);

    const whale::anim::MotionBuildManifest& manifest = session.manifest();
    std::printf("motion matching bake\n");
    std::printf("  library:   %s\n", library.string().c_str());
    std::printf("  database:  %s\n", (std::filesystem::path(options.mm_bake) / "motion.kmm").string().c_str());
    std::printf("  manifest:  %s\n",
                (std::filesystem::path(options.mm_bake) / "motion.kmm.manifest.json").string().c_str());
    std::printf("  poses:     %u (%u unique frames)\n", manifest.pose_count,
                manifest.unique_value_count);
    std::printf("  assets:    %u (%u mirrored) on %u dimensions\n", manifest.asset_count,
                manifest.mirrored_asset_count, manifest.dimension_count);
    std::printf("  hash:      %016llx\n",
                static_cast<unsigned long long>(manifest.database_hash));
    std::printf("  bake:      %.3f ms\n", session.last_bake_ms());
    std::printf("  search:    avg %.4f ms, max %.4f ms over %u steps\n",
                search_total / static_cast<whale::f64>(kPlaybackSteps), search_max, kPlaybackSteps);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    whale::log_init("whale-editor", whale::LogLevel::Info);
    Options parsed = parse_options(argc, argv);
    whale::editor::EditorOptions options = resolve_paths(parsed.editor, argv[0]);
    if (options.automation_requested && options.automation_token.empty()) {
        std::fprintf(stderr,
                     "whale_editor: --automation-token is required when the endpoint is requested\n");
        whale::log_shutdown();
        return 2;
    }
    if (options.automation_port > 65535u) {
        std::fprintf(stderr, "whale_editor: --automation-port must be 0..65535\n");
        whale::log_shutdown();
        return 2;
    }
    if (!options.mm_bake.empty()) {
        const int result = run_mm_bake(options);
        whale::log_shutdown();
        return result;
    }
    // Native hot restart re-runs this executable with the same arguments.
    if (options.restart_executable.empty()) {
        std::error_code error;
        options.restart_executable = std::filesystem::absolute(argv[0], error);
        if (error) {
            options.restart_executable = argv[0];
        }
    }
    if (options.restart_arguments.empty()) {
        for (int index = 1; index < argc; ++index) {
            options.restart_arguments.emplace_back(argv[index]);
        }
    }

    whale::editor::EditorApp app;
    const int result = app.run(options);

    whale::log_shutdown();
    return result;
}
