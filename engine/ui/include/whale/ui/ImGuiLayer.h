#pragma once

#include "whale/core/Config.h"
#include "whale/platform/Event.h"

#include "imgui.h"

#include <string>
#include <vector>

namespace whale {
namespace platform {
class Window;
}
namespace rhi {
class Device;
class Texture;
} // namespace rhi
} // namespace whale

namespace whale::ui {

// Fonts for the UI. Localised builds need this: ImGui's default font is a 13 px
// bitmap with no glyph beyond ASCII, so Japanese, Korean, Chinese, Cyrillic and
// Vietnamese text renders as `?` boxes unless a real font is merged in.
//
// Set through set_font_spec() before initialize(); the spec is applied while the
// atlas is still being built, which is the only point where adding a font is a
// no-op for the backend instead of a texture rebuild.
struct FontSpec {
    // Rasterised size in points. ImGui scales this by the DPI scale at draw time
    // (io.ConfigDpiScaleFonts), so a 16 here is 16 pt on every monitor.
    f32 size_px = 16.0f;
    // Optional TrueType/OpenType primary font. Empty keeps ImGui's built-in bitmap
    // font, which is fine for a debug build and wrong for a shipped one.
    std::string primary_path;
    // Optional second font merged into the atlas for coverage the primary lacks -
    // in practice one CJK font. Its glyphs are used only when the primary has no
    // glyph for the codepoint, so Latin text keeps the primary's shapes.
    std::string fallback_path;
    // Adds the common CJK ideograph ranges plus kana and hangul to the fallback.
    bool cjk_ranges = true;
    // Adds Vietnamese diacritics to the primary font. Latin-1 alone drops `ế`.
    bool vietnamese_ranges = true;
};

// Owns the ImGui context, the SDL3 platform backend, and ImGui's Vulkan renderer backend.
//
// Events arrive through platform::EventSink: Window::poll_events() delivers them before
// the engine input system, and ImGui's SDL3 backend consumes the native pointer in place.
// The renderer backend is initialized for a fixed Rgba8Unorm UI target (not the sRGB
// swapchain), which keeps its pipeline valid across swapchain recreation.
class ImGuiLayer final : public platform::EventSink {
public:
    ImGuiLayer();
    ~ImGuiLayer() override;

    ImGuiLayer(const ImGuiLayer&) = delete;
    ImGuiLayer& operator=(const ImGuiLayer&) = delete;

    // Fonts must be described before initialize(); the atlas is built once, with
    // the backend, during initialization.
    void set_font_spec(FontSpec spec) { font_spec_ = std::move(spec); }
    [[nodiscard]] const FontSpec& font_spec() const { return font_spec_; }
    // Name of the font actually in use ("default" for the built-in bitmap font), for
    // the HUD and for a support log that needs to say which atlas was built.
    [[nodiscard]] const std::string& font_name() const { return font_name_; }

    // `ini_path` is created when missing. Pass an empty string to disable persistence.
    [[nodiscard]] bool initialize(platform::Window& window, rhi::Device& device,
                                  const std::string& ini_path);
    void shutdown();

    void on_event(const platform::Event& event) override;

    void begin_frame();
    void end_frame();

    [[nodiscard]] ImDrawData* draw_data() const;
    [[nodiscard]] bool initialized() const { return initialized_; }
    [[nodiscard]] bool wants_keyboard() const;
    [[nodiscard]] bool wants_mouse() const;

    // Registers the texture with the backend for ImGui::Image and returns its ImTextureID.
    // The descriptor is freed only by remove_texture(); cache one per texture generation.
    [[nodiscard]] ImTextureID add_texture(rhi::Texture& texture);
    void remove_texture(ImTextureID id);

    // Updates DisplaySize/FramebufferScale without a platform backend frame; used when the
    // window is resized between polls. ImGui_ImplSDL3_NewFrame() already does this, so it is
    // only needed for the first frame.
    void sync_display_size();

    // Persists the current docking layout to io.IniFilename (no-op when disabled).
    void save_layout();

    // Debug: overrides io.DisplayFramebufferScale after the SDL3 backend updates it.
    // This exercises the logical-points -> pixels path (125%, 150%, ...) without changing
    // the OS DPI, and is never used in normal runs.
    void set_frame_scale_override(f32 scale) { frame_scale_override_ = scale; }

private:
    struct RetiredTexture {
        ImTextureID id = 0;
        u64 frame_index = 0;
    };

    void collect_retired_textures(bool force = false);
    void build_fonts();

    platform::Window* window_ = nullptr;
    rhi::Device* device_ = nullptr;
    std::string ini_path_;
    std::vector<RetiredTexture> retired_textures_;
    f32 frame_scale_override_ = 0.0f;
    bool initialized_ = false;
    FontSpec font_spec_;
    std::string font_name_ = "default";
};

} // namespace whale::ui
