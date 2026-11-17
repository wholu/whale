#include "whale/editor/EditorContext.h"

#include "whale/editor/Landscape.h"

#include "imgui.h"

#include <string>
#include <vector>

namespace whale::editor {
namespace {

class LandscapePanel final : public Panel {
public:
    const char* name() const override { return landscape_panel_name(); }

    void draw(EditorContext& context) override {
        if (!context.panels.landscape) {
            return;
        }
        if (!ImGui::Begin(name(), &context.panels.landscape)) {
            ImGui::End();
            return;
        }
        LandscapeEditor* editor = context.landscape;
        if (editor == nullptr) {
            ImGui::TextDisabled("Landscape tools are not available in this host.");
            ImGui::End();
            return;
        }

        if (ImGui::Button("Create 1 km Landscape", ImVec2(-1.0f, 0.0f))) {
            editor->create_landscape();
            if (editor->component() != nullptr &&
                editor->component()->foliage_types.empty()) {
                (void)editor->add_foliage_type(
                    FoliageType{"assets/foliage/grass.kmesh", 200.0f, 0.6f, 0.75f, 1.25f});
                (void)editor->add_foliage_type(
                    FoliageType{"assets/foliage/tree.kmesh", 4.0f, 3.0f, 0.8f, 1.4f});
            }
            context.selection.set(editor->target());
            editor->set_editing(true);
            context.status = "Created 1 km landscape";
        }

        bool editing = editor->editing();
        if (ImGui::Checkbox("Landscape edit mode", &editing)) {
            editor->set_editing(editing);
            context.status = editing ? "Landscape edit mode on" : "Landscape edit mode off";
        }
        ImGui::SameLine();
        ImGui::TextDisabled(editor->has_landscape() ? "target ready" : "no terrain");

        LandscapeComponent* landscape = editor->component();
        if (landscape == nullptr || !landscape->valid()) {
            ImGui::Separator();
            ImGui::TextWrapped("Create a landscape to enable sculpt, splat, and foliage "
                               "brushes. Brush strokes paint with LMB in the viewport and "
                               "undo as one transaction.");
            ImGui::End();
            return;
        }

        LandscapeBrushSettings& brush = editor->brush();
        ImGui::Separator();
        static const char* kTools[] = {"Raise", "Lower", "Smooth", "Flatten",
                                       "Paint Layer", "Foliage Paint", "Foliage Erase"};
        int tool = static_cast<int>(brush.tool);
        if (ImGui::Combo("Tool", &tool, kTools, 7)) {
            brush.tool = static_cast<LandscapeTool>(tool);
        }
        ImGui::DragFloat("Radius (m)", &brush.radius, 0.5f, 1.0f, 400.0f, "%.1f");
        ImGui::SliderFloat("Falloff", &brush.falloff, 0.0f, 1.0f, "%.2f");
        ImGui::SliderFloat("Strength", &brush.strength, 0.0f, 1.0f, "%.2f");

        if (brush.tool == LandscapeTool::PaintLayer) {
            static const char* kLayers[] = {"Ground", "Rock", "Grass", "Dirt"};
            int layer = static_cast<int>(brush.layer);
            if (ImGui::Combo("Layer", &layer, kLayers, 4)) {
                brush.layer = static_cast<u32>(layer);
            }
            ImGui::Checkbox("Erase layer", &brush.invert);
        }

        if (landscape_tool_paints_foliage(brush.tool)) {
            ImGui::Separator();
            if (landscape->foliage_types.empty()) {
                ImGui::TextDisabled("No foliage types.");
            } else {
                std::vector<std::string> labels;
                std::vector<const char*> pointers;
                labels.reserve(landscape->foliage_types.size());
                pointers.reserve(landscape->foliage_types.size());
                for (usize index = 0; index < landscape->foliage_types.size(); ++index) {
                    labels.push_back(std::to_string(index) + ": " +
                                     landscape->foliage_types[index].mesh);
                }
                for (const std::string& label : labels) {
                    pointers.push_back(label.c_str());
                }
                int type = static_cast<int>(brush.foliage_type);
                if (type >= static_cast<int>(pointers.size())) {
                    type = static_cast<int>(pointers.size()) - 1;
                }
                if (ImGui::Combo("Foliage type", &type, pointers.data(),
                                 static_cast<int>(pointers.size()))) {
                    brush.foliage_type = static_cast<u32>(type);
                }
                if (brush.foliage_type >= landscape->foliage_types.size()) {
                    brush.foliage_type = 0;
                }
                FoliageType& settings = landscape->foliage_types[brush.foliage_type];
                ImGui::DragFloat("Density / 1000 m2", &settings.density, 1.0f, 0.0f,
                                 5000.0f, "%.1f");
                ImGui::DragFloat("Min spacing", &settings.min_radius, 0.05f, 0.0f, 20.0f,
                                 "%.2f");
                ImGui::SliderFloat("Min scale", &settings.min_scale, 0.1f, 4.0f);
                ImGui::SliderFloat("Max scale", &settings.max_scale, 0.1f, 4.0f);
                ImGui::SliderFloat("Paint density", &brush.foliage_pressure, 0.0f, 1.0f);
                if (ImGui::Button("Fill 10,000 instances")) {
                    const u32 added = editor->fill_foliage_type(brush.foliage_type, 10000);
                    context.status = "Filled " + std::to_string(added) + " foliage instances";
                }
            }
            if (ImGui::Button("Add grass type")) {
                (void)editor->add_foliage_type(
                    FoliageType{"assets/foliage/grass.kmesh", 200.0f, 0.6f, 0.75f, 1.25f});
            }
            ImGui::SameLine();
            if (ImGui::Button("Add tree type")) {
                (void)editor->add_foliage_type(
                    FoliageType{"assets/foliage/tree.kmesh", 4.0f, 3.0f, 0.8f, 1.4f});
            }
        }

        ImGui::Separator();
        ImGui::Text("Grid %u x %u  (%.1f m)", landscape->resolution, landscape->resolution,
                    static_cast<f64>(landscape->size_meters));
        ImGui::Text("Height scale %.1f m", static_cast<f64>(landscape->height_scale));
        ImGui::Text("Foliage %zu", editor->foliage_count());
        const LandscapeBrushPreview& preview = editor->preview();
        if (preview.valid) {
            const u32 texels = preview.empty()
                                   ? 0u
                                   : (preview.max_x - preview.min_x + 1) *
                                         (preview.max_y - preview.min_y + 1);
            ImGui::Text("Brush %.1f m / %u texels", static_cast<f64>(preview.radius), texels);
            ImGui::Text("Center %.1f, %.1f, %.1f", static_cast<f64>(preview.center.x),
                        static_cast<f64>(preview.center.y), static_cast<f64>(preview.center.z));
        } else {
            ImGui::TextDisabled("Brush: hover the terrain");
        }
        if (editor->stroke_active()) {
            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "Stroke active");
        }
        ImGui::TextDisabled("LMB drag paints; Ctrl+Z undoes the stroke.");
        ImGui::End();
    }
};

} // namespace

std::unique_ptr<Panel> make_landscape_panel() {
    return std::make_unique<LandscapePanel>();
}

} // namespace whale::editor