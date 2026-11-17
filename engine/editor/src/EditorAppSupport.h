#pragma once

// Internal bridge for the editor shell, split out of the original EditorApp.cpp unit by the
// module-layout split lane and kept next to the sources (never installed).
//
// Three helpers were left behind in per-unit anonymous namespaces while sibling units still
// called them, which cannot link: an unnamed-namespace name has internal linkage, so
// EditorAppRun.cpp reported "use of undeclared identifier". This header declares them once and
// the owners (EditorAppUi.cpp, EditorApp.cpp) define them in `namespace whale::editor`.
//
// It deliberately opens no namespace of its own: EditorAppImpl.h includes it from inside the
// includer's `namespace whale::editor {`, and re-opening `whale::editor` nested inside itself breaks
// the definition of `EditorApp::Impl`. Every include site therefore owns the enclosing scope.

#include "whale/core/Config.h"
#include "whale/editor/EditorApp.h"

#include <filesystem>
#include <span>

// Screenshot capture conversion; defined in EditorApp.cpp.
[[nodiscard]] bool write_capture_png(const std::filesystem::path& path,
                                     std::span<const u8> pixels, u32 width, u32 height,
                                     bool bgra);

// Defined in EditorAppUi.cpp: the dockspace host and the orientation cross-check overlay.
void draw_dockspace(whale::editor::EditorApp::Impl& app);
void draw_orientation_overlay();
