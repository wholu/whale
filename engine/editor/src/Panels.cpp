#include "whale/editor/EditorContext.h"

#include <memory>
#include <vector>

namespace whale::editor {

const char* hierarchy_panel_name() {
    return "Hierarchy";
}
const char* inspector_panel_name() {
    return "Inspector";
}
const char* viewport_panel_name() {
    return "Viewport";
}
const char* asset_panel_name() {
    return "Asset Browser";
}
const char* console_panel_name() {
    return "Console";
}
const char* stats_panel_name() {
    return "Stats";
}
const char* anim_graph_panel_name() {
    return "Animation Graph";
}
const char* sequencer_panel_name() {
    return "Sequencer";
}
const char* landscape_panel_name() {
    return "Landscape";
}
const char* blueprint_panel_name() {
    return "Blueprint";
}

// Registration order is centralized here; each concrete panel stays in its own translation unit.
std::vector<std::unique_ptr<Panel>> make_editor_panels() {
    std::vector<std::unique_ptr<Panel>> panels;
    panels.push_back(make_hierarchy_panel());
    panels.push_back(make_inspector_panel());
    panels.push_back(make_viewport_panel());
    panels.push_back(make_asset_browser_panel());
    panels.push_back(make_console_panel());
    panels.push_back(make_stats_panel());
    panels.push_back(make_anim_graph_panel());
    panels.push_back(make_sequencer_panel());
    panels.push_back(make_property_matrix_panel());
    panels.push_back(make_landscape_panel());
    panels.push_back(make_blueprint_panel());
    panels.push_back(make_material_panel());
    // F1 procedural graph authoring panel.
    panels.push_back(make_sprout_panel());
    panels.push_back(make_motion_panel());
    // Mosaic residency/layer/minimap panel. Registering it does not make the
    // tab visible; PanelState::mosaic stays false until --mosaic or the View
    // menu opens it.
    panels.push_back(make_mosaic_panel());
    return panels;
}

} // namespace whale::editor
