#pragma once

#include "whale/core/Config.h"
#include "whale/facet/DrawList.h"
#include "whale/facet/Text.h"

#include <memory>

namespace whale::ui {

// Hosts whale::facet paint commands inside the existing ImGui foreground draw list.
// Keeping this adapter separate means engine/facet has no renderer dependency and
// the retained UI uses exactly the same UI target/composite (and therefore the
// same orientation) as the editor and game overlays.
class FacetPainter {
public:
    FacetPainter();
    ~FacetPainter();

    FacetPainter(const FacetPainter&) = delete;
    FacetPainter& operator=(const FacetPainter&) = delete;

    // Adds the baked text faces and builds the atlas. Call after ImGui layer
    // initialization and before the first frame.
    [[nodiscard]] bool initialize();
    void shutdown();

    // `imgui_texture` is the value returned by ImGuiLayer::add_texture. The
    // asset document maps names to the numeric ids used by DrawCommand.
    void register_texture(u64 id, void* imgui_texture);
    void unregister_texture(u64 id);
    void clear_textures();

    // Measures in logical units. The root's layout context calls this while the
    // same baked faces are used for painting at physical resolution.
    [[nodiscard]] const facet::TextMeasurer& text_measurer() const;

    void paint(const facet::DrawList& draw_list, f32 dpi_scale) const;

    [[nodiscard]] bool valid() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace whale::ui
