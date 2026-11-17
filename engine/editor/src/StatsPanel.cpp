#include "whale/editor/EditorContext.h"

#include "imgui.h"

#include <array>

namespace whale::editor {
namespace {

class StatsPanel final : public Panel {
public:
    const char* name() const override { return stats_panel_name(); }

    void draw(EditorContext& context) override {
        if (!context.panels.stats) {
            return;
        }
        if (!ImGui::Begin(name(), &context.panels.stats)) {
            ImGui::End();
            return;
        }

        const FrameStats& stats = context.stats;
        // Short stacked rows and wrapped text keep the default 1280x720 bottom-right
        // dock readable instead of clipping the "avg" line and viewport size.
        ImGui::Text("Frame %llu", static_cast<unsigned long long>(context.frame_index));
        ImGui::TextWrapped("CPU %.2f ms (avg %.2f)", static_cast<f64>(stats.cpu_ms),
                           static_cast<f64>(stats.average()));
        ImGui::TextWrapped("Scene %.2f ms / UI %.2f ms", static_cast<f64>(stats.scene_ms),
                           static_cast<f64>(stats.ui_ms));
        ImGui::Separator();
        ImGui::Text("%u entities, %u draws", stats.entities, stats.draw_calls);
        ImGui::Text("%u passes, %u verts", stats.graph_passes, stats.ui_vertices);
        ImGui::TextWrapped("Viewport %ux%u", context.viewport_width, context.viewport_height);
        ImGui::Separator();
        ImGui::TextDisabled("sRGB reference");
        ImGui::ColorButton("50% gray", ImVec4(0.5f, 0.5f, 0.5f, 1.0f),
                           ImGuiColorEditFlags_NoTooltip, ImVec2(36.0f, 18.0f));
        ImGui::SameLine();
        ImGui::ColorButton("albedo", ImVec4(0.78f, 0.34f, 0.24f, 1.0f),
                           ImGuiColorEditFlags_NoTooltip, ImVec2(36.0f, 18.0f));
        ImGui::Separator();

        std::array<f32, FrameStats::kHistory> ordered{};
        const u32 count = stats.history_count;
        for (u32 index = 0; index < count; ++index) {
            const u32 source = (stats.history_head + FrameStats::kHistory - count + index) %
                               FrameStats::kHistory;
            ordered[index] = stats.history[source];
        }
        ImGui::PlotLines("Frame ms", ordered.data(), static_cast<int>(count), 0, nullptr, 0.0f,
                         50.0f, ImVec2(0.0f, 70.0f));
        ImGui::End();
    }
};

} // namespace

std::unique_ptr<Panel> make_stats_panel() {
    return std::make_unique<StatsPanel>();
}

} // namespace whale::editor