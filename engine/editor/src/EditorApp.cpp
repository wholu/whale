// The editor application. EditorApp::Impl moved into EditorAppImpl.h with this lane, and
// the run loop, the ImGui helpers and the dialogs moved, verbatim and unchanged, into the
// units beside it:
//   EditorAppUi.cpp
//   EditorAppRun.cpp
//   EditorAppDialogs.cpp
//
// The include block stays here so the file still compiles and the target keeps one entry
// point.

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

bool write_capture_png(const std::filesystem::path& path, std::span<const u8> pixels, u32 width,
                       u32 height, bool bgra) {
    std::vector<u8> rgba(static_cast<usize>(width) * height * 4u);
    for (u32 row = 0; row < height; ++row) {
        for (u32 x = 0; x < width; ++x) {
            const usize source = (static_cast<usize>(row) * width + x) * 4u;
            const usize target = (static_cast<usize>(row) * width + x) * 4u;
            const u8* texel = pixels.data() + source;
            rgba[target + 0] = bgra ? texel[2] : texel[0];
            rgba[target + 1] = texel[1];
            rgba[target + 2] = bgra ? texel[0] : texel[2];
            rgba[target + 3] = 255;
        }
    }
    return golden::write_png(path, width, height, rgba, false);
}

} // namespace whale::editor


namespace whale::editor {

EditorApp::EditorApp() : impl_(std::make_unique<Impl>()) {}
EditorApp::~EditorApp() = default;

int EditorApp::run(const EditorOptions& options) {
    return impl_->run(options);
}

} // namespace whale::editor

