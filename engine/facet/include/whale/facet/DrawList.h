#pragma once

#include "whale/facet/Brush.h"
#include "whale/facet/Types.h"

#include <string>
#include <string_view>
#include <vector>

namespace whale::facet {

enum class DrawKind : u8 {
    SolidRect,
    TexturedRect,
    NineSlice,
    Text,
};

// A backend-neutral paint command. Coordinates are logical UI units with a
// top-left origin and Y growing down, matching the rest of the UI stack and
// ImGui. The host applies `DrawList::scale` exactly once.
struct DrawCommand {
    DrawKind kind = DrawKind::SolidRect;
    Rect rect{};
    bool has_clip = false;
    Rect clip{};
    Brush brush{};
    f32 opacity = 1.0f;
    f32 rotation = 0.0f;
    f32 border_width = 0.0f;

    std::string text;
    std::string font = "body";
    f32 font_size = 16.0f;
    TextAlign text_align = TextAlign::Left;
    TextVerticalAlign text_vertical_align = TextVerticalAlign::Center;

    u64 sequence = 0;
};

class DrawList {
public:
    void clear();
    void set_scale(f32 scale);
    [[nodiscard]] f32 scale() const { return scale_; }
    void set_viewport(Rect viewport);

    void push_clip(const Rect& clip);
    void pop_clip();
    [[nodiscard]] bool has_clip() const { return !clip_stack_.empty(); }
    [[nodiscard]] const Rect& current_clip() const;

    // Subtree transform for animation: appended commands are scaled around
    // `pivot` then translated. The stack is balanced by the caller.
    void push_transform(Vec2 translation, f32 scale, Vec2 pivot);
    void pop_transform();

    void add_solid(const Rect& rect, const Color& color, f32 corner_radius = 0.0f,
                   f32 opacity = 1.0f, f32 rotation = 0.0f);
    void add_brush(const Rect& rect, const Brush& brush, f32 opacity = 1.0f,
                   f32 rotation = 0.0f);
    void add_border(const Rect& rect, const Color& color, f32 width, f32 corner_radius = 0.0f,
                    f32 opacity = 1.0f);
    void add_text(const Rect& rect, std::string_view text, const std::string& font, f32 font_size,
                  const Color& color, TextAlign align, TextVerticalAlign vertical_align,
                  f32 opacity = 1.0f, f32 rotation = 0.0f);

    [[nodiscard]] const std::vector<DrawCommand>& commands() const { return commands_; }
    [[nodiscard]] std::size_t size() const { return commands_.size(); }
    [[nodiscard]] const Rect& viewport() const { return viewport_; }

private:
    void append(DrawCommand command);

    std::vector<DrawCommand> commands_;
    std::vector<Rect> clip_stack_;
    struct Transform {
        Vec2 translation{};
        f32 scale = 1.0f;
        Vec2 pivot{};
    };
    std::vector<Transform> transform_stack_;
    Rect viewport_{};
    f32 scale_ = 1.0f;
    u64 next_sequence_ = 1;
};

} // namespace whale::facet
