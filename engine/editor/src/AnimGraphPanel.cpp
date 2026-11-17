// The animation-graph panel. Its helpers, the class and the member bodies moved,
// verbatim and unchanged, into the units beside it:
//   AnimGraphPanelCore.cpp (the panel core: construction, the panel name and the per-frame draw)
//   AnimGraphPanelDocument.cpp (undo/redo, source loading, the toolbar and the file round-trip)
//   AnimGraphPanelCanvas.cpp (the node canvas: interaction, links, panning and framing)
//   AnimGraphPanelDetails.cpp (the inspector, mask and state-machine editors, parameters, preview and diagnostics)
//   AnimGraphPanelImpl.h (the class: declarations and data members)
//   AnimGraphPanelSupport.h (the anonymous-namespace helpers)
//
// The include block stays here so the file still compiles and the target keeps one
// entry point.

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

// The class and the shared helpers live in headers that are self-contained (they open and close
// `namespace whale::editor` themselves), so both includes stay outside any namespace: re-opening
// `whale::editor` nested inside itself breaks the definition of `AnimGraphPanel::` members.
#include "AnimGraphPanelImpl.h"
#include "AnimGraphPanelSupport.h"

namespace whale::editor {

std::unique_ptr<Panel> make_anim_graph_panel() {
    return std::make_unique<AnimGraphPanel>();
}

} // namespace whale::editor
