#include "whale/ui/UiTheme.h"

#include "imgui.h"

#include <algorithm>

namespace whale::ui {
namespace {

ImGuiStyle g_base_style;
bool g_initialized = false;

ImVec4 rgba(u8 r, u8 g, u8 b, u8 a = 255) {
    return ImVec4(static_cast<f32>(r) / 255.0f, static_cast<f32>(g) / 255.0f,
                  static_cast<f32>(b) / 255.0f, static_cast<f32>(a) / 255.0f);
}

void build_base_style() {
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 4.0f;
    style.ChildRounding = 3.0f;
    style.FrameRounding = 3.0f;
    style.PopupRounding = 3.0f;
    style.ScrollbarRounding = 6.0f;
    style.GrabRounding = 3.0f;
    style.TabRounding = 3.0f;
    style.WindowPadding = ImVec2(8.0f, 8.0f);
    style.FramePadding = ImVec2(6.0f, 3.0f);
    style.ItemSpacing = ImVec2(6.0f, 4.0f);
    style.WindowBorderSize = 1.0f;
    style.FrameBorderSize = 0.0f;
    style.WindowMenuButtonPosition = ImGuiDir_None;

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_WindowBg] = rgba(28, 30, 34);
    colors[ImGuiCol_ChildBg] = rgba(24, 26, 30);
    colors[ImGuiCol_PopupBg] = rgba(32, 34, 39, 245);
    colors[ImGuiCol_Border] = rgba(58, 62, 70);
    colors[ImGuiCol_FrameBg] = rgba(43, 46, 53);
    colors[ImGuiCol_FrameBgHovered] = rgba(56, 60, 69);
    colors[ImGuiCol_FrameBgActive] = rgba(66, 71, 82);
    colors[ImGuiCol_TitleBg] = rgba(23, 25, 29);
    colors[ImGuiCol_TitleBgActive] = rgba(38, 42, 49);
    colors[ImGuiCol_MenuBarBg] = rgba(23, 25, 29);
    colors[ImGuiCol_ScrollbarBg] = rgba(24, 26, 30);
    colors[ImGuiCol_ScrollbarGrab] = rgba(66, 71, 82);
    colors[ImGuiCol_CheckMark] = rgba(104, 168, 255);
    colors[ImGuiCol_SliderGrab] = rgba(104, 168, 255);
    colors[ImGuiCol_SliderGrabActive] = rgba(140, 190, 255);
    colors[ImGuiCol_Button] = rgba(52, 57, 66);
    colors[ImGuiCol_ButtonHovered] = rgba(70, 78, 92);
    colors[ImGuiCol_ButtonActive] = rgba(86, 96, 112);
    colors[ImGuiCol_Header] = rgba(52, 58, 70);
    colors[ImGuiCol_HeaderHovered] = rgba(70, 80, 98);
    colors[ImGuiCol_HeaderActive] = rgba(84, 98, 120);
    colors[ImGuiCol_Separator] = rgba(58, 62, 70);
    colors[ImGuiCol_Tab] = rgba(30, 33, 38);
    colors[ImGuiCol_TabHovered] = rgba(70, 80, 98);
    colors[ImGuiCol_TabSelected] = rgba(52, 58, 70);
    colors[ImGuiCol_TabDimmed] = rgba(26, 28, 33);
    colors[ImGuiCol_TabDimmedSelected] = rgba(42, 46, 54);
    colors[ImGuiCol_DockingPreview] = rgba(104, 168, 255, 180);
    colors[ImGuiCol_DockingEmptyBg] = rgba(18, 19, 22);
    colors[ImGuiCol_Text] = rgba(222, 226, 234);
    colors[ImGuiCol_TextDisabled] = rgba(128, 134, 146);
    colors[ImGuiCol_PlotLines] = rgba(120, 210, 150);
    colors[ImGuiCol_PlotHistogram] = rgba(104, 168, 255);
    colors[ImGuiCol_TextSelectedBg] = rgba(104, 168, 255, 80);
    colors[ImGuiCol_NavCursor] = rgba(104, 168, 255);
    g_base_style = style;
    g_initialized = true;
}

} // namespace

void apply_editor_theme(f32 dpi_scale) {
    if (!g_initialized) {
        build_base_style();
    }
    ImGuiStyle& style = ImGui::GetStyle();
    style = g_base_style;
    const f32 scale = std::max(dpi_scale, 0.5f);
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
}

} // namespace whale::ui
