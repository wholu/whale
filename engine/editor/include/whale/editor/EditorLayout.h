#pragma once

#include "imgui.h"

namespace whale::editor {

// The dockspace id is stable across sessions because it is derived from a fixed string;
// window names are the layout keys. build_default_layout() runs only when
// DockBuilderGetNode() is null (first launch, reset, or a fresh ini).
inline constexpr const char* kDockspaceName = "WhaleDockspace";

[[nodiscard]] ImGuiID build_default_layout(ImGuiID dockspace_id, const ImVec2& size);

} // namespace whale::editor
