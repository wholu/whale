#include "whale/editor/EditorLayout.h"

#include "whale/editor/EditorContext.h"

#include "imgui_internal.h"

namespace whale::editor {

ImGuiID build_default_layout(ImGuiID dockspace_id, const ImVec2& size) {
    ImGui::DockBuilderRemoveNode(dockspace_id);
    ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace_id, size);

    ImGuiID center = dockspace_id;
    ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.20f, nullptr, &center);
    const ImGuiID left_bottom =
        ImGui::DockBuilderSplitNode(left, ImGuiDir_Down, 0.42f, nullptr, &left);
    ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.25f, nullptr, &center);
    const ImGuiID right_bottom =
        ImGui::DockBuilderSplitNode(right, ImGuiDir_Down, 0.28f, nullptr, &right);
    ImGuiID bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.22f, nullptr, &center);

    ImGui::DockBuilderDockWindow(hierarchy_panel_name(), left);
    ImGui::DockBuilderDockWindow(asset_panel_name(), left_bottom);
    // E4/E7: the Blueprint graph shares the viewport node as a tab. Dock the
    // viewport last so it stays the active tab on first launch; --blueprint
    // focuses the graph explicitly.
    ImGui::DockBuilderDockWindow(blueprint_panel_name(), center);
    // Mosaic is a big world overview (grid + minimap), so it shares the center
    // node. Docked before the viewport so a fresh layout still opens the
    // viewport; --mosaic focuses the panel explicitly.
    ImGui::DockBuilderDockWindow(mosaic_panel_name(), center);
    ImGui::DockBuilderDockWindow(viewport_panel_name(), center);
    ImGui::DockBuilderDockWindow(anim_graph_panel_name(), center);
    ImGui::DockBuilderDockWindow(material_panel_name(), center);
    // E6 MM panel shares the center node. Docked before the viewport so the
    // viewport stays the active tab unless --mm-debug focuses the panel.
    ImGui::DockBuilderDockWindow(motion_panel_name(), center);
    ImGui::DockBuilderDockWindow(inspector_panel_name(), right);
    ImGui::DockBuilderDockWindow(landscape_panel_name(), right);
    ImGui::DockBuilderDockWindow(sprout_panel_name(), right);
    ImGui::DockBuilderDockWindow(stats_panel_name(), right_bottom);
    // The bottom row holds the console and sequencer as tabs on the left and the
    // property matrix on the right. When the matrix is hidden its empty dock node
    // collapses, so the console/sequencer keep the full width on first launch.
    ImGuiID bottom_left = ImGui::DockBuilderSplitNode(bottom, ImGuiDir_Left, 0.55f, nullptr,
                                                      &bottom);
    ImGui::DockBuilderDockWindow(console_panel_name(), bottom_left);
    ImGui::DockBuilderDockWindow(sequencer_panel_name(), bottom_left);
    ImGui::DockBuilderDockWindow(property_matrix_panel_name(), bottom);
    ImGui::DockBuilderFinish(dockspace_id);
    return dockspace_id;
}

} // namespace whale::editor
